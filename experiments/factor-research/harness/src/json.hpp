#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace factor {

// Minimal JSON reader for the metrics.json files this harness writes.
struct Json {
  enum class Kind { Null, Bool, Number, String, Array, Object };
  Kind kind{Kind::Null};
  double number{};
  bool boolean{};
  std::string text;
  std::vector<Json> items;
  std::vector<std::string> keys;  // parallel to items for objects

  const Json* find(std::string_view key) const;  // object member or nullptr
  double as_number() const;                       // throws unless Kind::Number
};

Json parse_json(std::string_view text);

}  // namespace factor
