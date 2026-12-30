#!/usr/bin/env bash
set -euo pipefail

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
candidate_dir=${1:-"$backend_root/data/fnspid/sector_training_full"}
reference_dir=${2:-"$backend_root/data/fnspid/sector_training"}
details=${ARRAKIS_PARITY_DETAILS:-0}
sectors=(XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY)
status=0

for symbol in "${sectors[@]}"; do
  awk -F, -v symbol="$symbol" -v details="$details" '
    BEGIN {
      split("article_count positive_proportion neutral_proportion negative_proportion average_sentiment max_positive_sentiment max_negative_sentiment sentiment_stddev time_decayed_sentiment entity_weighted_sentiment holding_sentiment abnormal_news_volume article_novelty source_weighted_sentiment cross_article_disagreement sector_breadth macro_news_count news_coverage news_freshness_hours embedding_0 embedding_1 embedding_2 embedding_3 embedding_4 embedding_5 embedding_6 embedding_7", names, " ")
      for (i = 1; i <= 27; ++i) column_name[i + 10] = names[i]
    }
    FNR == NR { reference[FNR] = $0; reference_rows = FNR; next }
    {
      if (FNR == 1) {
        if ($0 != reference[FNR]) {
          printf "%s: header differs\n", symbol
          failed = 1
        }
        next
      }
      if (!(FNR in reference)) {
        printf "%s: candidate has extra row %d\n", symbol, FNR
        failed = 1
        next
      }
      split(reference[FNR], expected, ",")
      split($0, actual, ",")
      if (expected[1] != actual[1]) {
        printf "%s: row %d date differs: %s vs %s\n", symbol, FNR, expected[1], actual[1]
        failed = 1
        next
      }
      for (column = 11; column <= 37; ++column) {
        difference = actual[column] - expected[column]
        if (difference < 0) difference = -difference
        scale = expected[column]
        if (scale < 0) scale = -scale
        if (difference > 1e-6 + scale * 1e-6) {
          feature_differences[column]++
          if (details == 1) {
            printf "DETAIL,%s,%d,%s,%.10g,%.10g\n", symbol, FNR, column_name[column], expected[column], actual[column]
          }
          if (!(column in first_row)) {
            first_row[column] = FNR
            first_expected[column] = expected[column]
            first_actual[column] = actual[column]
          }
        }
      }
      ++rows
    }
    END {
      if (reference_rows != FNR) {
        printf "%s: row count differs (reference %d, candidate %d)\n", symbol, reference_rows, FNR
        failed = 1
      }
      total = 0
      for (column = 11; column <= 37; ++column) {
        if (feature_differences[column] > 0) {
          total += feature_differences[column]
          printf "%s: %s differs on %d rows; first row %d expected %.10g got %.10g\n", \
            symbol, column_name[column], feature_differences[column], first_row[column], first_expected[column], first_actual[column]
        }
      }
      if (!failed && total == 0) printf "%s: %d rows, all 27 news features within tolerance\n", symbol, rows
      if (failed || total > 0) exit 1
    }
  ' "$reference_dir/$symbol.csv" "$candidate_dir/$symbol.csv" || status=1
done

exit "$status"
