// Scores the saved Federal Reserve statements and minutes with the frozen FinBERT ONNX model.
// Usage: score_text <repo_root> <data_dir> [minutes_sentence_limit]
// Writes one part file per document under raw/fed_text_parts (resumable), then raw/fed_text.csv.
#include "arrakis/news/finbert.hpp"

#include "common.hpp"
#include "fed_calendar.hpp"
#include "fed_html.hpp"
#include "text_scores.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <sstream>
#include <tuple>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>

namespace fe = factor_events;

namespace {

struct Document {
    std::string file;  // name under raw/fed_docs
    std::string type;  // statement or minutes
    fe::Day release;
};

constexpr std::size_t kBatch = 16;

std::filesystem::path part_path(const std::filesystem::path& parts, const std::string& file) {
    return parts / (file + ".tsv");
}

bool read_part(const std::filesystem::path& part, fe::TextScore& out, const Document& doc) {
    std::ifstream in(part);
    if (!in) return false;
    std::string header, row;
    std::getline(in, header);
    std::getline(in, row);
    if (header != "release\ttype\ttone\tsentences\tfile" || row.empty()) return false;
    std::stringstream fields(row);
    std::string release, type, tone, sentences, file;
    std::getline(fields, release, '\t');
    std::getline(fields, type, '\t');
    std::getline(fields, tone, '\t');
    std::getline(fields, sentences, '\t');
    std::getline(fields, file, '\t');
    if (release != fe::iso(doc.release) || type != doc.type || file != doc.file) return false;
    out.release = doc.release;
    out.type = type;
    out.tone = std::stod(tone);
    out.sentences = std::stoul(sentences);
    out.file = file;
    return true;
}

void write_part(const std::filesystem::path& part, const fe::TextScore& score) {
    const auto temporary = std::filesystem::path(part.string() + ".tmp");
    {
        std::ofstream out(temporary);
        out << std::setprecision(12) << "release\ttype\ttone\tsentences\tfile\n"
            << fe::iso(score.release) << '\t' << score.type << '\t' << score.tone << '\t' << score.sentences << '\t' << score.file << '\n';
    }
    std::filesystem::rename(temporary, part);
}

const std::regex& article_time_pattern() {
    static const std::regex pattern{R"(class="article__time"[^>]*>([A-Za-z]+ [0-9]{1,2}, [0-9]{4})<)"};
    return pattern;
}

// Sentences that will be scored for one document. Throws when the document does not match its calendar entry or
// has no minutes section to score.
std::vector<std::string> document_sentences(const Document& doc, const std::string& html, std::size_t minutes_limit) {
    if (doc.type == "statement") {
        std::smatch m;
        if (!std::regex_search(html, m, article_time_pattern()) || fe::parse_english_date(m[1].str()) != doc.release) {
            throw std::runtime_error("statement date does not match its file: " + doc.file);
        }
    }
    const std::string text = fe::article_text(html);
    std::string source = text;
    if (doc.type == "minutes") {
        const auto views = fe::participants_views(text);
        if (!views) throw std::runtime_error("minutes without a Participants' Views section: " + doc.file);
        source = *views;
    }
    auto sentences = fe::sentences(source);
    if (doc.type == "minutes" && minutes_limit > 0 && sentences.size() > minutes_limit) sentences.resize(minutes_limit);
    if (sentences.empty()) throw std::runtime_error("no scoreable sentences: " + doc.file);
    return sentences;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: score_text <repo_root> <data_dir> [minutes_sentence_limit]\n";
        return 64;
    }
    const std::filesystem::path root = argv[1];
    const std::filesystem::path raw = std::filesystem::path(argv[2]) / "raw";
    const std::filesystem::path docs_dir = raw / "fed_docs";
    const std::filesystem::path parts = raw / "fed_text_parts";
    // 0 means all sentences. Set a limit only if full minutes are too slow; it is recorded in the CSV.
    const std::size_t minutes_limit = argc > 3 ? std::stoul(argv[3]) : 0;
    std::filesystem::create_directories(parts);

    const auto calendar = fe::load_fed_calendar(raw);
    fe::check_calendar(calendar, 2015, 2026);

    std::vector<Document> docs;
    std::set<std::string> meeting_statements;
    for (const auto& meeting : calendar.meetings) {
        if (meeting.statement) {
            const std::string file = "monetary" + fe::iso(*meeting.statement).substr(0, 4) + fe::iso(*meeting.statement).substr(5, 2) +
                                     fe::iso(*meeting.statement).substr(8, 2) + "a.htm";
            docs.push_back({file, "statement", *meeting.statement});
            meeting_statements.insert(file);
        }
        if (meeting.minutes_meeting) {
            if (!meeting.minutes_release) throw std::runtime_error("minutes without a release date: " + fe::iso(meeting.date));
            const std::string file = "fomcminutes" + fe::iso(*meeting.minutes_meeting).substr(0, 4) +
                                     fe::iso(*meeting.minutes_meeting).substr(5, 2) + fe::iso(*meeting.minutes_meeting).substr(8, 2) + ".htm";
            docs.push_back({file, "minutes", *meeting.minutes_release});
        }
    }
    std::sort(docs.begin(), docs.end(), [](const Document& a, const Document& b) { return std::tie(a.release, a.type) < std::tie(b.release, b.type); });
    for (const auto& doc : docs) {
        if (!std::filesystem::exists(docs_dir / doc.file)) throw std::runtime_error("missing Fed document " + doc.file);
    }
    std::size_t skipped_statements = 0;
    for (const auto& entry : std::filesystem::directory_iterator(docs_dir)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("monetary", 0) == 0 && name.ends_with("a.htm") && !meeting_statements.contains(name)) ++skipped_statements;
    }

    // Dry run: checks every document's dates and minutes section without loading FinBERT. Prints one line each.
    if (std::getenv("ARRAKIS_SCORE_DRY_RUN") != nullptr) {
        std::size_t failures = 0;
        for (const auto& doc : docs) {
            try {
                const auto sentences = document_sentences(doc, fe::read_file(docs_dir / doc.file), minutes_limit);
                std::cout << "ok " << doc.type << ' ' << doc.file << " release=" << fe::iso(doc.release) << " sentences=" << sentences.size() << '\n';
            } catch (const std::exception& e) {
                ++failures;
                std::cout << "FAIL " << doc.type << ' ' << doc.file << ": " << e.what() << '\n';
            }
        }
        std::cout << "dry run: documents=" << docs.size() << " failures=" << failures << '\n';
        return failures == 0 ? 0 : 1;
    }

    arrakis::news::FinbertSession model((root / "backend/models/finbert/model.onnx").string(), (root / "backend/models/finbert/vocab.txt").string(),
                                        "finbert-pinned", "vocab-pinned");
    if (!model.ready()) throw std::runtime_error("FinBERT ONNX session is unavailable");

    std::size_t scored = 0, reused = 0, sentences_total = 0;
    const auto started = std::chrono::steady_clock::now();
    for (const auto& doc : docs) {
        const auto part = part_path(parts, doc.file);
        fe::TextScore score;
        if (read_part(part, score, doc)) {
            ++reused;
            continue;
        }
        const auto sentences = document_sentences(doc, fe::read_file(docs_dir / doc.file), minutes_limit);
        double total = 0.0;
        for (std::size_t i = 0; i < sentences.size(); i += kBatch) {
            const std::size_t end = std::min(sentences.size(), i + kBatch);
            const std::vector<std::string> batch(sentences.begin() + static_cast<std::ptrdiff_t>(i), sentences.begin() + static_cast<std::ptrdiff_t>(end));
            for (const auto& value : model.infer(batch)) total += value.sentiment_score;
        }
        score.release = doc.release;
        score.type = doc.type;
        score.tone = total / static_cast<double>(sentences.size());
        score.sentences = sentences.size();
        score.file = doc.file;
        write_part(part, score);
        ++scored;
        sentences_total += sentences.size();
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << "scored " << doc.file << " sentences=" << sentences.size() << " elapsed_s=" << elapsed << '\n';
    }

    // Assemble the CSV. Changed share compares each statement with the previous meeting statement.
    std::vector<fe::TextScore> rows;
    for (const auto& doc : docs) {
        fe::TextScore score;
        if (!read_part(part_path(parts, doc.file), score, doc)) throw std::runtime_error("unscored document " + doc.file);
        rows.push_back(score);
    }
    std::optional<std::string> previous_statement;
    for (auto& row : rows) {
        if (row.type != "statement") continue;
        const std::string current = fe::article_text(fe::read_file(docs_dir / row.file));
        if (previous_statement) row.changed_share = fe::changed_word_share(*previous_statement, current);
        previous_statement = current;
    }
    fe::write_text_scores(raw / "fed_text.csv", rows);
    std::cout << "documents=" << rows.size() << " scored_now=" << scored << " reused=" << reused << " sentences_scored_now=" << sentences_total
              << " statements_not_meetings=" << skipped_statements << " minutes_limit=" << minutes_limit << '\n';
    return 0;
}
