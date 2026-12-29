# Frontend

React, TypeScript and Vite dashboard for ETF prices and published research. It reads research and live bars from
the C++ API. Quotes (Finnhub) and price charts (Twelve Data) come through the `edge` gateway, which holds the keys.

The 11 sector ETFs have news-based forecasts; the 7 context ETFs have market-only forecasts. Text is plain
language: no internal IDs or warning banners. Each article links to its source. The app never executes trades.

## Develop

```sh
cp .env.example .env
npm ci
npm run dev        # proxies /api and /ws; use http://localhost:3000 (the Compose UI) to include prices
npm run lint && npm run build
```

| Variable | Purpose |
|---|---|
| `VITE_MARKET_API_BASE_URL` | API root, normally `/api/v1` |
| `VITE_MARKET_API_WS_URL` | WebSocket path, normally `/ws/v1/market` |
| `VITE_MARKET_API_PROXY_TARGET` | Dev-server proxy target only |

Vite puts every `VITE_*` value in the browser bundle, so anyone who can open the site can read it. Never put a key there.

`Dockerfile` builds the app and serves it with nginx, which proxies the API and the gateway.
