# Finnhub free-tier capture limits and handling

Checked 2026-12-05 against Finnhub's public pages:

- [Finnhub API documentation](https://finnhub.io/docs/api)
- [Finnhub pricing](https://finnhub.io/pricing)
- [Finnhub Terms of Service](https://finnhub.io/terms-of-service)

The API docs say one API key can open only one WebSocket connection at a time. The API docs do not
state a symbol cap, and Finnhub's client-rendered pricing page did not expose a readable numeric
cap in the public text response. The free-plan limit is commonly listed as **50 WebSocket symbols**,
but that number is not independently verified from the text-readable official page as of this
check. The runner enforces a ceiling of 50 and the configured universe has 18 unique
symbols; verify the account's current cap before a full market-hours capture. The docs describe the
WebSocket Trades endpoint and say a message may contain multiple trades.

The Terms page sets a **30 API calls/second global ceiling on top of each plan's limit**. It does
not state the free plan's per-minute REST quota. Finnhub's pricing page is client-rendered and its
numeric REST quota was not available in the public text response when checked. That quota therefore
remains **unverified** here; the capture runner makes no REST calls. Confirm the account's current
quota before adding any REST polling. WebSocket connect/subscribe is the only provider interaction
in this capture flow.

Finnhub's terms say all listed plans are strictly for personal use unless explicitly stated
otherwise; they prohibit redistributing or sharing access to Finnhub data **or derived results**
without written approval. Personal plans cannot be used by a business, even internally, without
written approval. They also say data must be deleted when the subscription to that data ends.
Accordingly these captures are private, local research artifacts, ignored by Git, and must not be
published, shared, or used as public dashboard/API data. This summary is not a legal interpretation;
the linked terms control and can change without notice.

The recorder stores each received WebSocket frame unchanged with wall-clock Unix nanoseconds and
steady-clock monotonic nanoseconds. The monotonic values are from the host's `std::steady_clock`
domain and are meaningful for relative ordering/spacing within that capture only; they are not
portable across boots or machines. Captures are private and excluded from the repository.

Capture safety envelope: one connection; at most 50 configured symbols; no REST; one-hour maximum
per run; US regular-session start guard (weekdays, 09:30–16:00 America/New_York); retry only after
connection failure, at 5/10/20 second exponential delays, with at most four total attempts. `--smoke` bypasses
the session-hours guard only and is capped at 60 seconds, with retries disabled.

## First capped capture

For Monday, 2026-12-07, start at 09:30 ET from the repository root with:

```sh
./bench/capture_live.sh --duration 3600
```

This captures at most the first hour (09:30–10:30 ET) across the 18 configured sector/context
symbols. The output directory is unique under `data/captures/2026-12-07/`; the script refuses to
start outside regular US market hours and refuses durations that cross 16:00 ET. The estimate for
the complete run is **up to 256 MiB of finalized capture files** (four 64 MiB segments maximum).
Budget up to roughly **512 MiB peak** because the bounded temporary spool can hold another 256 MiB
before segment finalization. Actual use is unknown until a market-hours run; no per-hour trade rate
has been measured. A longer session would require separate capped hourly runs.
