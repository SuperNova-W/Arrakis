#include "json.hpp"

#include "common.hpp"

#include <cstdlib>

namespace factor {
namespace {

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  Json value() {
    skip_space();
    require(pos_ < text_.size(), "json: unexpected end of input");
    const char c = text_[pos_];
    if (c == '{') return object();
    if (c == '[') return array();
    if (c == '"') {
      Json out;
      out.kind = Json::Kind::String;
      out.text = string();
      return out;
    }
    if (c == 't' || c == 'f' || c == 'n') return literal();
    return number();
  }

  bool at_end() {
    skip_space();
    return pos_ == text_.size();
  }

 private:
  void skip_space() {
    while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\n' || text_[pos_] == '\r' ||
                                   text_[pos_] == '\t')) {
      ++pos_;
    }
  }

  void expect(char c) {
    skip_space();
    require(pos_ < text_.size() && text_[pos_] == c, std::string("json: expected '") + c + "'");
    ++pos_;
  }

  bool consume(char c) {
    skip_space();
    if (pos_ < text_.size() && text_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  Json object() {
    Json out;
    out.kind = Json::Kind::Object;
    expect('{');
    if (consume('}')) return out;
    do {
      skip_space();
      out.keys.push_back(string());
      expect(':');
      out.items.push_back(value());
    } while (consume(','));
    expect('}');
    return out;
  }

  Json array() {
    Json out;
    out.kind = Json::Kind::Array;
    expect('[');
    if (consume(']')) return out;
    do {
      out.items.push_back(value());
    } while (consume(','));
    expect(']');
    return out;
  }

  std::string string() {
    expect('"');
    std::string out;
    while (pos_ < text_.size() && text_[pos_] != '"') {
      if (text_[pos_] == '\\' && pos_ + 1 < text_.size()) ++pos_;
      out += text_[pos_++];
    }
    expect('"');
    return out;
  }

  Json literal() {
    Json out;
    if (text_.substr(pos_, 4) == "null") {
      pos_ += 4;
    } else if (text_.substr(pos_, 4) == "true") {
      out.kind = Json::Kind::Bool;
      out.boolean = true;
      pos_ += 4;
    } else if (text_.substr(pos_, 5) == "false") {
      out.kind = Json::Kind::Bool;
      pos_ += 5;
    } else {
      throw std::runtime_error("json: bad literal");
    }
    return out;
  }

  Json number() {
    const std::string token(text_.substr(pos_));
    char* end = nullptr;
    const double parsed = std::strtod(token.c_str(), &end);
    require(end != token.c_str(), "json: bad number");
    pos_ += static_cast<std::size_t>(end - token.c_str());
    Json out;
    out.kind = Json::Kind::Number;
    out.number = parsed;
    return out;
  }

  std::string_view text_;
  std::size_t pos_{0};
};

}  // namespace

const Json* Json::find(std::string_view key) const {
  if (kind != Kind::Object) return nullptr;
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (keys[i] == key) return &items[i];
  }
  return nullptr;
}

double Json::as_number() const {
  require(kind == Kind::Number, "json: expected a number");
  return number;
}

Json parse_json(std::string_view text) {
  Parser parser(text);
  Json out = parser.value();
  require(parser.at_end(), "json: trailing characters");
  return out;
}

}  // namespace factor
