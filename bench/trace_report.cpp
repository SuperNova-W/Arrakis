#include "core.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {
struct Point {
    std::string session;
    std::string parent_id;
    std::string clock_domain;
    std::int64_t monotonic{}, wall{};
    std::int64_t clock_uncertainty_ns{};
    bool external{};
    bool clock_domain_verified{};
};
struct Edge {
    std::string child, parent, relation, session;
    std::uint64_t first_receive_ms{}, last_receive_ms{};
};
struct EdgeSummary {
    std::uint64_t count{}, missing_parent{}, with_receive_bounds{};
    std::uint64_t earliest_first_receive{}, latest_last_receive{};
    std::map<std::string, std::uint64_t> child_count_by_parent, parent_count_by_child;
};

constexpr std::size_t kMaxLineBytes = 65'536;
constexpr std::uint64_t kMaxRecords = 10'000'000;
constexpr std::uint64_t kMaxBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;

template <typename Callback>
void read_bounded_lines(std::istream& input, std::uint64_t& bytes, Callback&& callback) {
    std::string line;
    line.reserve(1024);
    char value{};
    while (input.get(value)) {
        if (++bytes > kMaxBytes) throw std::runtime_error("trace report total byte limit");
        if (value == '\n') {
            callback(line);
            line.clear();
            continue;
        }
        if (line.size() >= kMaxLineBytes) throw std::runtime_error("trace report line byte limit");
        line.push_back(value);
    }
    if (!input.eof()) throw std::runtime_error("trace read failure");
    if (!line.empty()) throw std::runtime_error("trace has an incomplete final JSONL line");
}

std::pair<const Point*, std::uint64_t> related_point(
    const std::string& id, const std::string& stage,
    const std::map<std::pair<std::string, std::string>, Point>& points,
    const std::set<std::pair<std::string, std::string>>& ambiguity,
    const std::map<std::pair<std::string, std::string>,
                   std::vector<std::pair<std::string, const Point*>>>& children_by_parent_stage) {
    const auto direct = points.find({id, stage});
    if (direct != points.end()) {
        if (ambiguity.contains({id, stage})) return {nullptr, 2};
        return {&direct->second, 0};
    }
    const auto found = children_by_parent_stage.find({stage, id});
    if (found == children_by_parent_stage.end()) return {nullptr, 0};
    if (found->second.size() != 1U || ambiguity.contains({found->second.front().first, stage}))
        return {nullptr, 2};
    return {found->second.front().second, 1};
}

bool comparable_clock_domain(const Point& left, const Point& right) {
    if (left.external || right.external) return false;
    if (left.session == right.session) {
        return left.clock_domain.empty() || right.clock_domain.empty() || left.clock_domain == right.clock_domain;
    }
    return !left.clock_domain.empty() && left.clock_domain == right.clock_domain &&
        left.clock_domain_verified && right.clock_domain_verified;
}

std::int64_t combined_clock_uncertainty(const Point& left, const Point& right) {
    if (left.clock_uncertainty_ns < 0 || right.clock_uncertainty_ns < 0 ||
        right.clock_uncertainty_ns > std::numeric_limits<std::int64_t>::max() - left.clock_uncertainty_ns)
        return std::numeric_limits<std::int64_t>::max();
    return left.clock_uncertainty_ns + right.clock_uncertainty_ns;
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) throw std::invalid_argument("usage: arrakis-trace-report TRACE.jsonl [TRACE.jsonl ...]");
        std::map<std::pair<std::string, std::string>, Point> points;
        std::map<std::string, std::set<std::string>> id_sessions;
        std::vector<Edge> edges;
        std::set<std::tuple<std::string, std::string, std::string, std::string>> edge_keys;
        std::uint64_t suppressed{}, ambiguous{}, edge_duplicates{}, records{}, bytes{}, parent_refs{}, parent_resolved{};
        std::uint64_t parent_missing{}, parent_cross_session{}, parent_ambiguous{}, unparented{};
        std::set<std::pair<std::string, std::string>> ambiguity;
        std::set<std::string> ids, sessions, summaries, sources;
        for (int file_index = 1; file_index < argc; ++file_index) {
            std::ifstream file(argv[file_index], std::ios::binary);
            if (!file) throw std::runtime_error("cannot open trace");
            read_bounded_lines(file, bytes, [&](const std::string& line) {
                if (line.empty() || ++records > kMaxRecords) throw std::runtime_error("trace report record limit or empty line");
                const auto o = boost::json::parse(line).as_object();
                const auto stage = std::string(o.at("stage").as_string());
                if (stage == "trace_summary") {
                    suppressed += o.at("suppressed").to_number<std::uint64_t>();
                    summaries.insert(std::string(o.at("session").as_string()));
                    return;
                }
                const auto id = std::string(o.at("event_id").as_string());
                const auto parent_id = o.if_contains("parent_id") ? std::string(o.at("parent_id").as_string()) : std::string{};
                const auto session = std::string(o.at("session").as_string());
                sources.insert(o.if_contains("load_source") ? std::string(o.at("load_source").as_string()) : "unspecified");
                if (stage == "lineage_edge") {
                    const auto relation = std::string(o.at("relation").as_string());
                    const auto first = o.at("source_first_receive_unix_ms").to_number<std::uint64_t>();
                    const auto last = o.at("source_last_receive_unix_ms").to_number<std::uint64_t>();
                    if (id.empty() || parent_id.empty() || relation.empty() ||
                        (first != 0 && last != 0 && first > last))
                        throw std::runtime_error("invalid trace lineage edge");
                    if (!edge_keys.emplace(session, id, parent_id, relation).second) {
                        ++edge_duplicates;
                        return;
                    }
                    edges.push_back({id, parent_id, relation, session, first, last});
                    sessions.insert(session);
                    return;
                }
                const auto key = std::make_pair(id, stage);
                Point point{session, parent_id,
                    o.if_contains("clock_domain") ? std::string(o.at("clock_domain").as_string()) : std::string{},
                    o.at("monotonic_ns").to_number<std::int64_t>(),
                    o.at("unix_ns").to_number<std::int64_t>(),
                    o.if_contains("clock_uncertainty_ns")
                        ? o.at("clock_uncertainty_ns").to_number<std::int64_t>() : 0,
                    o.at("external_time").as_bool(),
                    o.if_contains("clock_domain_verified") && o.at("clock_domain_verified").as_bool()};
                sessions.insert(point.session);
                ids.insert(id);
                id_sessions[id].insert(point.session);
                if (!points.emplace(key, std::move(point)).second) {
                    ++ambiguous;
                    ambiguity.insert(key);
                }
            });
        }
        for (const auto& [key, point] : points) {
            (void)key;
            if (point.parent_id.empty()) { ++unparented; continue; }
            ++parent_refs;
            const auto parent = id_sessions.find(point.parent_id);
            if (parent == id_sessions.end()) { ++parent_missing; continue; }
            ++parent_resolved;
            if (parent->second.size() != 1U || !parent->second.contains(point.session)) ++parent_cross_session;
        }
        for (const auto& key : ambiguity) {
            const auto point = points.find(key);
            if (point != points.end() && !point->second.parent_id.empty()) ++parent_ambiguous;
        }
        std::map<std::pair<std::string, std::string>,
                 std::vector<std::pair<std::string, const Point*>>> children_by_parent_stage;
        for (const auto& [key, point] : points) {
            if (!point.parent_id.empty()) children_by_parent_stage[{key.second, point.parent_id}].push_back({key.first, &point});
        }
        std::set<std::string> edge_child_ids;
        std::map<std::string, std::set<std::string>> edge_child_sessions;
        for (const auto& edge : edges) {
            edge_child_ids.insert(edge.child);
            edge_child_sessions[edge.child].insert(edge.session);
        }
        std::map<std::string, EdgeSummary> edge_summaries;
        for (const auto& edge : edges) {
            auto& summary = edge_summaries[edge.relation];
            ++summary.count;
            ++summary.child_count_by_parent[edge.parent];
            ++summary.parent_count_by_child[edge.child];
            if (ids.contains(edge.parent) || edge_child_ids.contains(edge.parent)) ++parent_resolved;
            else { ++parent_missing; ++summary.missing_parent; }
            if (const auto parent_sessions = id_sessions.find(edge.parent); parent_sessions != id_sessions.end()) {
                if (parent_sessions->second.size() != 1U || !parent_sessions->second.contains(edge.session))
                    ++parent_cross_session;
            } else if (const auto child_sessions = edge_child_sessions.find(edge.parent);
                       child_sessions != edge_child_sessions.end()) {
                if (child_sessions->second.size() != 1U || !child_sessions->second.contains(edge.session))
                    ++parent_cross_session;
            }
            if (edge.first_receive_ms != 0 && edge.last_receive_ms != 0) {
                ++summary.with_receive_bounds;
                summary.earliest_first_receive = summary.earliest_first_receive == 0
                    ? edge.first_receive_ms : std::min(summary.earliest_first_receive, edge.first_receive_ms);
                summary.latest_last_receive = std::max(summary.latest_last_receive, edge.last_receive_ms);
            }
        }

        const std::vector<std::pair<std::string, std::string>> pairs{
            {"exchange", "websocket_receive"}, {"websocket_receive", "parse_complete"},
            {"parse_complete", "producer_enqueue_begin"}, {"producer_enqueue_begin", "producer_enqueue_return"},
            {"producer_enqueue_return", "produce_ack"},
            {"parse_complete", "spool_append_complete"}, {"spool_append_complete", "producer_enqueue_begin"},
            {"producer_enqueue_begin", "produce_ack"}, {"producer_enqueue_begin", "consume"},
            {"produce_ack", "consume"},
            {"consume", "watermark_passed"}, {"checkpoint_persist", "kafka_transaction_commit"},
            {"incremental_feature_publish_begin", "incremental_feature_publish_complete"},
            {"incremental_feature_publish_complete", "feature_checkpoint_persist"},
            {"daily_feature_consume", "signal_emit"}};
        boost::json::object stages;
        for (const auto& [begin, end] : pairs) {
            arrakis::bench::Histogram histogram;
            std::uint64_t missing{}, cross_clock{}, source_clock_unbounded{}, repeated{}, parent_linked{}, invalid_clock{};
            std::int64_t max_clock_uncertainty_ns{};
            std::string measurement_clock = "same-process session monotonic only";
            for (const auto& id : ids) {
                const auto a = points.find({id, begin});
                if (a == points.end()) continue;
                if (ambiguity.contains({id, begin})) { ++repeated; continue; }
                const auto [end_point, relationship] = related_point(
                    id, end, points, ambiguity, children_by_parent_stage);
                if (relationship == 2U) { ++repeated; continue; }
                if (end_point == nullptr) { ++missing; continue; }
                if (relationship == 1U) ++parent_linked;
                if (begin == "exchange" && (a->second.external || end_point->external)) {
                    ++source_clock_unbounded;
                    continue;
                }
                if (!comparable_clock_domain(a->second, *end_point)) {
                    ++cross_clock;
                    continue;
                }
                if (a->second.monotonic < 0 || end_point->monotonic < a->second.monotonic) {
                    ++invalid_clock;
                    continue;
                }
                histogram.record_ns(end_point->monotonic - a->second.monotonic);
                max_clock_uncertainty_ns = std::max(max_clock_uncertainty_ns,
                    combined_clock_uncertainty(a->second, *end_point));
                if (a->second.session != end_point->session)
                    measurement_clock = "shared verified linux boot/time-namespace CLOCK_MONOTONIC";
            }
            auto summary = histogram.json();
            summary["measurement_clock"] = measurement_clock;
            summary["maximum_timestamp_quantization_bound_ns"] = max_clock_uncertainty_ns;
            summary["missing_pair"] = missing;
            summary["cross_clock_unmeasured"] = cross_clock;
            summary["source_clock_offset_unbounded"] = source_clock_unbounded;
            if (begin == "exchange") summary["source_clock_offset_status"] = "unbounded; source and host clocks are unsynchronized";
            summary["ambiguous_pair"] = repeated;
            summary["parent_linked_samples"] = parent_linked;
            summary["invalid_monotonic_order"] = invalid_clock;
            stages[begin + "_to_" + end] = std::move(summary);
        }
        struct LineageSpanSpec { std::string relation, begin, end, label; };
        const std::vector<LineageSpanSpec> span_specs{
            {"raw_occurrence_to_bar", "websocket_receive", "bar_checkpoint_persist",
             "receive-occurrence to the durable bar/checkpoint transition that first recorded the contributing bar"},
            {"raw_occurrence_to_emit", "websocket_receive", "emit",
             "receive-occurrence to bar output visibility after Kafka transaction commit (hybrid) or acknowledged outbox publication (legacy)"},
            {"raw_occurrence_to_emit", "watermark_passed", "emit",
             "watermark-passed occurrence to bar output visibility through its raw-occurrence lineage edge"},
            {"aligned_trigger_bar_to_incremental_feature", "feature_bar_consume",
             "incremental_feature_publish_complete",
             "aligned trigger-bar consume to the incremental feature publish; this edge set excludes rolling-history dependencies"}};
        boost::json::object lineage_spans;
        for (const auto& spec : span_specs) {
            arrakis::bench::Histogram histogram;
            std::uint64_t edges_for_relation{}, missing_endpoint{}, cross_clock{}, ambiguous_endpoint{}, invalid_order{};
            std::int64_t max_clock_uncertainty_ns{};
            bool used_cross_process_domain = false;
            for (const auto& edge : edges) {
                if (edge.relation != spec.relation) continue;
                ++edges_for_relation;
                const auto begin = points.find({edge.parent, spec.begin});
                const auto end = points.find({edge.child, spec.end});
                if (begin == points.end() || end == points.end()) { ++missing_endpoint; continue; }
                if (ambiguity.contains({edge.parent, spec.begin}) || ambiguity.contains({edge.child, spec.end})) {
                    ++ambiguous_endpoint;
                    continue;
                }
                if (!comparable_clock_domain(begin->second, end->second)) { ++cross_clock; continue; }
                if (begin->second.monotonic < 0 || end->second.monotonic < begin->second.monotonic) {
                    ++invalid_order;
                    continue;
                }
                histogram.record_ns(end->second.monotonic - begin->second.monotonic);
                max_clock_uncertainty_ns = std::max(max_clock_uncertainty_ns,
                    combined_clock_uncertainty(begin->second, end->second));
                used_cross_process_domain |= begin->second.session != end->second.session;
            }
            const auto span_key = spec.begin == "watermark_passed"
                ? spec.relation + "_" + spec.begin + "_to_" + spec.end
                : spec.relation + "_to_" + spec.end;
            lineage_spans[span_key] = boost::json::object{
                {"scope", spec.label}, {"linked_edges", edges_for_relation},
                {"missing_stage_endpoint", missing_endpoint}, {"cross_clock_unmeasured", cross_clock},
                {"ambiguous_stage_endpoint", ambiguous_endpoint}, {"invalid_monotonic_order", invalid_order},
                {"measurement_clock", used_cross_process_domain
                    ? "shared verified linux boot/time-namespace CLOCK_MONOTONIC"
                    : "same-process session CLOCK_MONOTONIC only"},
                {"maximum_timestamp_quantization_bound_ns", max_clock_uncertainty_ns},
                {"duration", histogram.json()}};
        }
        std::size_t unfinished{};
        for (const auto& session : sessions) if (!summaries.contains(session)) ++unfinished;
        boost::json::array source_list;
        for (const auto& source : sources) source_list.emplace_back(source);
        boost::json::object lineage_json;
        for (const auto& [relation, summary] : edge_summaries) {
            std::uint64_t max_fanout{}, max_fanin{};
            for (const auto& [_, count] : summary.child_count_by_parent) max_fanout = std::max(max_fanout, count);
            for (const auto& [_, count] : summary.parent_count_by_child) max_fanin = std::max(max_fanin, count);
            lineage_json[relation] = boost::json::object{
                {"edges", summary.count}, {"missing_parent", summary.missing_parent},
                {"with_source_receive_bounds", summary.with_receive_bounds},
                {"unique_parents", summary.child_count_by_parent.size()},
                {"unique_children", summary.parent_count_by_child.size()},
                {"max_children_per_parent_fanout", max_fanout},
                {"max_parents_per_child_fanin", max_fanin},
                {"source_first_receive_min_unix_ms", summary.earliest_first_receive},
                {"source_last_receive_max_unix_ms", summary.latest_last_receive}};
        }
        std::cout << boost::json::serialize(boost::json::object{
            {"clock_policy", "same-process CLOCK_MONOTONIC pairs or cross-process pairs with identical verified Linux boot ID + time-namespace inode; exchange time is reported as unbounded source-clock offset and is never subtracted"},
            {"clock_uncertainty", "per-record timestamp quantization bound is 2*clock_getres(CLOCK_MONOTONIC); pair bound is the sum for its two endpoints and does not include event processing/scheduling delay"},
            {"duplicate_stage_records", ambiguous}, {"trace_records_suppressed", suppressed},
            {"duplicate_lineage_edges", edge_duplicates},
            {"trace_input_records", records}, {"trace_input_bytes", bytes},
            {"load_sources", std::move(source_list)}, {"sessions_without_summary", unfinished},
            {"parent_link_coverage", boost::json::object{
                {"references", parent_refs + edges.size()}, {"resolved", parent_resolved}, {"missing", parent_missing},
                {"cross_session", parent_cross_session}, {"ambiguous_parent_records", parent_ambiguous},
                {"unparented_records", unparented}}},
            {"lineage_edges", std::move(lineage_json)},
            {"lineage_spans", std::move(lineage_spans)},
            {"path_scope", boost::json::object{
                {"market_event_stages", "same-occurrence websocket-through-watermark durations; explicit raw-to-bar-to-feature multi-parent edges are summarized separately"},
                {"daily_news_signal", "parent-linked daily feature input to emitted signal; independent of market.features"}}},
            {"stages", std::move(stages)}}) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "arrakis-trace-report: " << error.what() << '\n';
        return 1;
    }
}
