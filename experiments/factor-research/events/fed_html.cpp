#include "fed_html.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <utility>

namespace factor_events {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string article_text(const std::string& html) {
    const auto marker = html.find("id=\"article\"");
    if (marker == std::string::npos) throw std::runtime_error("Fed page has no article element");
    const auto begin = html.find('>', marker) + 1;
    std::size_t pos = begin;
    int depth = 1;
    while (depth > 0) {
        const auto open = html.find("<div", pos);
        const auto close = html.find("</div", pos);
        if (close == std::string::npos) throw std::runtime_error("unterminated article element");
        if (open != std::string::npos && open < close) {
            ++depth;
            pos = open + 4;
        } else {
            --depth;
            pos = close + 5;
        }
    }
    std::string raw;
    bool in_tag = false;
    for (std::size_t i = begin; i < pos; ++i) {
        const char c = html[i];
        if (c == '<') {
            in_tag = true;
            raw.push_back(' ');
        } else if (c == '>') {
            in_tag = false;
        } else if (!in_tag) {
            raw.push_back(c);
        }
    }
    const std::vector<std::pair<std::string, std::string>> entities{
        {"&amp;", "&"}, {"&nbsp;", " "}, {"&quot;", "\""}, {"&#39;", "'"}, {"&rsquo;", "'"},
        {"&lsquo;", "'"}, {"&ndash;", "-"}, {"&mdash;", "-"}, {"&lt;", "<"}, {"&gt;", ">"}};
    for (const auto& [from, to] : entities) {
        for (std::size_t at = 0; (at = raw.find(from, at)) != std::string::npos; at += to.size()) {
            raw.replace(at, from.size(), to);
        }
    }
    // Curly apostrophe (U+2019) as UTF-8 bytes.
    for (std::size_t at = 0; (at = raw.find("\xE2\x80\x99", at)) != std::string::npos; at += 1) {
        raw.replace(at, 3, "'");
    }
    std::string clean;
    bool space = true;
    for (const char ch : raw) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            if (!space) clean.push_back(' ');
            space = true;
        } else {
            clean.push_back(ch);
            space = false;
        }
    }
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    return clean;
}

std::vector<std::string> sentences(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if ((c == '.' || c == '?' || c == '!') &&
            (i + 1 == text.size() || std::isspace(static_cast<unsigned char>(text[i + 1])))) {
            if (i + 1 - start > 25) out.push_back(text.substr(start, i + 1 - start));
            start = i + 1;
        }
    }
    if (start < text.size() && text.size() - start > 25) out.push_back(text.substr(start));
    return out;
}

std::vector<std::string> words(const std::string& text) {
    std::vector<std::string> out;
    std::string word;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c)) {
            word.push_back(static_cast<char>(std::tolower(c)));
        } else if (!word.empty()) {
            out.push_back(word);
            word.clear();
        }
    }
    if (!word.empty()) out.push_back(word);
    return out;
}

std::optional<std::string> participants_views(const std::string& text) {
    // Heading variants in the saved minutes: "Participants' Views" (most meetings); "Participants' View on Current
    // Conditions and the Economic Outlook" (minutes of 2018-11-08); and, in joint meetings from 2026, the
    // "Policymakers' Discussion of Current Conditions, the Economic Outlook, and Monetary Policy Considerations"
    // part of the section that starts with the financial stability discussion. The earliest heading wins.
    const std::vector<std::string> headings{"Participants' Views", "Participants' View on Current Conditions",
                                            "Policymakers' Discussion of Current Conditions"};
    std::optional<std::size_t> start;
    for (const auto& heading : headings) {
        const auto found = text.find(heading);
        if (found != std::string::npos && (!start || found < *start)) start = found;
    }
    if (!start) return std::nullopt;
    const auto end = text.find("Committee Policy Action", *start);
    return text.substr(*start, end == std::string::npos ? std::string::npos : end - *start);
}

double changed_word_share(const std::string& previous_text, const std::string& current_text) {
    const auto before_words = words(previous_text);
    const auto after_words = words(current_text);
    const std::set<std::string> before(before_words.begin(), before_words.end());
    const std::set<std::string> after(after_words.begin(), after_words.end());
    std::size_t only_one = 0;
    std::size_t either = 0;
    for (const auto& w : before) {
        ++either;
        if (!after.contains(w)) ++only_one;
    }
    for (const auto& w : after) {
        if (!before.contains(w)) {
            ++only_one;
            ++either;
        }
    }
    if (either == 0) throw std::runtime_error("changed word share needs non-empty statements");
    return static_cast<double>(only_one) / static_cast<double>(either);
}

}  // namespace factor_events
