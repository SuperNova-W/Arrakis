#pragma once

namespace arrakis::streaming {

enum class BloomExactClassification {
    hint_negative_new,
    hint_positive_duplicate,
    hint_positive_false_positive,
    hint_negative_duplicate_miss,
};

[[nodiscard]] constexpr BloomExactClassification classify_bloom_exact_lookup(
    const bool hint_positive, const bool exact_occurrence_exists) noexcept {
    if (hint_positive) {
        return exact_occurrence_exists
                   ? BloomExactClassification::hint_positive_duplicate
                   : BloomExactClassification::hint_positive_false_positive;
    }
    return exact_occurrence_exists
               ? BloomExactClassification::hint_negative_duplicate_miss
               : BloomExactClassification::hint_negative_new;
}

}  // namespace arrakis::streaming
