# SEC sector holdings extension attempt — 2026-12-23

## Outcome and request gate

No SEC request was made. Neither the process environment nor `backend/.env` had a `SEC_USER_AGENT` value. The assignment requires stopping before any SEC request in that case. To resume, the user must set `SEC_USER_AGENT` to a descriptive value in the form `Arrakis research <contact email>` (for example, in the process environment); the value must remain private and must only be sent in the SEC User-Agent header.

As a result, this work did not create `backend/data/metadata/sector_holdings_history_v2.csv`, an extension manifest, or new raw SEC data. The existing `sector_holdings_history.csv` and its manifest were left unchanged. No older N-Q, N-CSR, or N-CSRS filings were requested or included. The intended date span 2023q4 through the latest 2026 quarter remains unverified and is not represented as covered.

## Existing local coverage

The checked-in/local consolidated history contains 17 snapshots per sector, dated 2019-09-30 through 2023-09-30. This is the baseline already present before this attempt, not newly extended coverage.

| Sector | Existing periods | Snapshots | Mapped rows |
|---|---|---:|---:|
| XLB | 2019-09-30–2023-09-30 | 17 | 362 |
| XLC | 2019-09-30–2023-09-30 | 17 | 242 |
| XLE | 2019-09-30–2023-09-30 | 17 | 179 |
| XLF | 2019-09-30–2023-09-30 | 17 | 713 |
| XLI | 2019-09-30–2023-09-30 | 17 | 999 |
| XLK | 2019-09-30–2023-09-30 | 17 | 953 |
| XLP | 2019-09-30–2023-09-30 | 17 | 307 |
| XLRE | 2019-09-30–2023-09-30 | 17 | 453 |
| XLU | 2019-09-30–2023-09-30 | 17 | 386 |
| XLV | 2019-09-30–2023-09-30 | 17 | 818 |
| XLY | 2019-09-30–2023-09-30 | 17 | 792 |

The range is 17 quarter-end dates at three-month intervals. The snapshot date reflects `REPORT_DATE`; availability is separately represented by each filing's `available_from` date. There is no local evidence for periods before 2019 or after 2023-09-30.

## Parser fixture and validation

Added a compact synthetic N-PORT bulk-table ZIP fixture under `backend/data/metadata/sec_nport/fixtures/` and a shell check at `backend/tests/sec_nport_parser_fixture_test.sh`. The fixture exercises a selected XLK series, report and filing date parsing, issuer-to-ticker mapping, holding weights, and unresolved count. It also verifies that the downloader rejects a missing `SEC_USER_AGENT` before creating an archive.

Command and result:

```sh
backend/tests/sec_nport_parser_fixture_test.sh
# SEC N-PORT fixture parser and missing-User-Agent guard passed
```

The fixture is synthetic and validates the current bulk parser's expected column positions; it is not a substitute for a saved SEC filing or validation against a new official archive.

The existing baseline manifest has 17 rows per sector. Its combined issuer mapping coverage ranges from 40.0% (XLE) to 82.2% (XLRE), computed as `(issuer_rows - unresolved_rows) / issuer_rows`. The mapped weight sums range from 0.00% to 94.73%; 172 of 187 sector snapshots are below 90%. Consequently, weight totals cannot be considered close to 100% based on the mapped rows alone. This likely reflects unresolved issuer names and the existing manifest has only counts, not the identities of unmapped issuers. CUSIP/ISIN-to-ticker coverage was not independently measurable from the saved artifacts. Do not use these totals as a complete holdings validation.

No overlapping-quarter comparison was run against newly acquired data because no extension data was downloaded. No quarter-by-quarter constituent membership validation was possible beyond the saved baseline manifest and the fixture.

## Download statistics

- SEC requests: 0.
- New quarter archives: 0.
- New N-Q/N-CSR/N-CSRS filings: 0.
- New raw-data manifest entries: 0.
- Existing baseline/raw files modified: none.
- Request pacing: not applicable; no network request was made.

## Reproduction and resume commands

Fixture-only validation:

```sh
backend/tests/sec_nport_parser_fixture_test.sh
```

After the user supplies the required private environment value, download one quarter at a time with the existing downloader, keeping the value out of command text and logs:

```sh
backend/data/metadata/sec_nport/download_nport_archive.sh 2023q4 backend/data/metadata/sec_nport/raw
```

Repeat through the latest quarter confirmed available from SEC, with conservative spacing between requests. Record each source URL, UTC retrieval time, archive SHA-256, and parser version in the raw-data manifest. Then run the extractor into the new versioned output and its manifest, calculate per-sector/per-quarter counts, resolved and unresolved identifiers, and mapped weight totals, and compare overlapping quarters with the unchanged baseline. Investigate and document unresolved issuers before claiming complete weight coverage. Research legacy N-Q/N-CSR/N-CSRS filings separately and include only periods with verified point-in-time filing availability and reproducible constituent parsing.

## Limitations

This attempt only establishes that the existing parser can process the supplied fixture and that its downloader has a no-User-Agent guard. It does not extend holdings coverage, confirm which 2026 archive is latest, establish pre-2019 coverage, validate real filing schemas for newer archives, or establish full portfolio weight coverage. Current 2026 news polling will therefore continue to use the existing fallback behavior until a validated extension is created.
