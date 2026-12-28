# Events factor family

Event-timing and Fed-text features for all 18 ETFs (market-wide rows, symbol `*`). Written 2026-12-26 under
[PROTOCOL.md](../PROTOCOL.md). The family scores nothing against returns; the shared harness does that.

## Pipeline

1. `download.sh` saves Fed calendar pages, statements and minutes (polite, one request per second).
2. `score_text.sh <repo> <data> [limit]` runs FinBERT (frozen ONNX, at most 4 threads) on each statement and
   minutes document and writes `raw/fed_text.csv` (release date in column 1). It is resumable per document under
   `raw/fed_text_parts/`. Run it in tmux for long jobs.
3. `build.sh <repo> <data>` builds `events_factor`, which reads only the saved inputs and `fed_text.csv`. It never
   runs FinBERT, so the prefix check can call it cheaply.
4. `manifest.sh <data>` writes `manifest.json` (sources, terms, row counts, SHA-256 of raw files and panels).

Tests: `ctest` runs `events_tests` (calendar, visibility, shutdown, minutes timing, time zones, one hand-checked
statement change share). Build flags: Debug with ASan and UBSan, warnings as errors.

## Visibility rules

- A row for session *t* uses only events visible on *t*. Scheduled items are visible from 1 January of their year
  (the calendar is taken as known by then). Events on day *t* are visible on *t* (the earliest release is 08:30 and
  the FOMC decision is 14:00, both before 17:00 New York). A Sunday decision (15 March 2020) is visible from the
  next session (16 March).
- Statement and minutes scores are visible from their release day. Minutes are invisible before their release day,
  as printed on the calendar ("Released ...").
- Sessions come from NYSE rules (weekends, holidays from the rule set, Juneteenth from 2022, observed holidays),
  with the two funeral closures (2018-12-05, 2025-01-09) known seven days before. SPY rows are only checked against
  these rules; they are never used to count sessions.
- Monthly releases (CPI, employment, retail sales, industrial production, PPI): ALFRED lists contain every revision
  day. The builder keeps one date per calendar month, the day nearest the series' usual day (payrolls: no day
  preference), restricted to days 1 to 28. A month with no date is a gap (2025 shutdown, 2019 retail sales).
- Expected dates for a release come from the previous release: the usual day of the next month, or for payrolls the
  BLS rule (third Friday after the Saturday ending the week that contains the 12th of the reference month). The
  expected date is visible from the previous release. The actual date replaces it two sessions before release. A
  shutdown-delayed release therefore shows its expected date until shortly before the actual one.
- FOMC: scheduled meetings come from the saved calendar (8 per year, checked). Press conferences follow the calendar
  links. The 17-18 March 2020 meeting is visible as scheduled until its replacement (the unscheduled 15 March
  action) is visible on 16 March. The 2019-10-04 unscheduled call is included at its statement date (11 October).
  Notation votes are excluded.

## Features

See `dictionary.tsv` (generated). Groups: FOMC timing and Fed text tone (12), release timing (15), calendar rules
(9); 36 in all. Every feature is market-wide; the scorer fills ETF cells from the `*` row. No prior direction is set
(`none`). Missing values are empty fields, never zeros. Every feature is `real_time`: calendar dates and Fed texts
are not revised after publication.

## Fed minutes headings

The Participants' section of each minutes file is found by the first of three headings: "Participants' Views" (most
meetings); "Participants' View on Current Conditions..." (minutes of 2018-11-08, singular); and "Policymakers'
Discussion of Current Conditions, the Economic Outlook, and Monetary Policy Considerations" (minutes of 2026-10-28,
a joint meeting whose section starts after the financial stability discussion). The section ends at "Committee
Policy Action" (singular or plural). Every saved minutes file has one of these; none needed the fallback of scoring
the first 150 sentences after the staff review.

Before FinBERT starts, `ARRAKIS_SCORE_DRY_RUN=1 ./score_text.sh <repo> <data>` checks every statement and minutes
file (dates, section present, sentence count) and loads no model. The dry run found 98 statements and 95 minutes,
all valid, with 53 to 111 sentences per minutes section.

An earlier run looked for "Committee Policy Actions" (plural) and so scored minutes from the Participants' heading to
the end of the article; those part files were discarded and every document was rescored.

Removed on purpose: GDP and weekly claims (quarterly and weekly series whose revision lists cannot be reduced to one
release per period from the saved lists), earnings-season approximations (no dated source), and the hawkish/dovish
word lexicon (its keyword list could not be verified against the cited paper).

## Known limits

- Minutes are scored on the Participants' section only, not the staff review or the notation votes. The statement
  tone uses all statement text. The `minutes_limit` argument of score_text (default 0 = no limit) is recorded in its
  output but was not used for the delivered CSV.
- The "known from 1 January" rule leaves December rows without the next January FOMC decision (structural gap).
- Expected dates are approximations of the agencies' original calendars; the shutdown-delayed rows are
  therefore approximate by a few days. Revision-only ALFRED dates in months with two candidates are resolved by the
  nearest-day rule and may be wrong by 1 to 2 days in a few months.
- Two sessions before release is a documented lag, not a published rule. The NYSE special closures use a seven-day
  lag.
