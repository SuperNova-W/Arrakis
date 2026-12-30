#pragma once

#include "event_index.hpp"
#include "fed_calendar.hpp"
#include "text_scores.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace factor_events {

struct FeatureSpec {
    std::string name;
    std::string definition;
    std::string source;
    std::string publication_rule;
    std::string rationale;
};

// Event-derived and text-derived inputs, keyed by event type.
struct EventStore {
    std::map<std::string, std::vector<Event>> by_type;
    const std::vector<Event>& of(const std::string& type) const;
};

// Feature order and text shared by the panel, the dictionary and the checks.
const std::vector<FeatureSpec>& feature_specs();

// Value of every feature for one session, in feature_specs() order. Missing values are empty optionals.
std::vector<std::optional<double>> feature_row(Day session, const EventStore& events,
                                               const std::vector<TextScore>& statements,
                                               const std::vector<TextScore>& minutes);

}  // namespace factor_events
