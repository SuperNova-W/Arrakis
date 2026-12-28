#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace factor_events {

std::string read_file(const std::filesystem::path& path);
// Text of the page's article element: tags removed, common entities decoded, whitespace collapsed.
std::string article_text(const std::string& html);
// Sentences of at least 26 characters, split after . ? or ! followed by whitespace.
std::vector<std::string> sentences(const std::string& text);
// Lower-case ASCII word tokens.
std::vector<std::string> words(const std::string& text);
// Participants' section of minutes article text: from the first of the known heading variants to "Committee Policy
// Action" (or the end). Empty optional when no variant is present.
std::optional<std::string> participants_views(const std::string& text);
// Share of the combined vocabulary present in exactly one of the two texts: |A xor B| / |A or B|.
double changed_word_share(const std::string& previous_text, const std::string& current_text);

}  // namespace factor_events
