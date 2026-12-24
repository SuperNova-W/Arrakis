# Arrakis ETF research dashboard

React, TypeScript and Vite frontend for ETF prices and published research. Quotes come from
Finnhub; historical charts come from Twelve Data. Local Compose builds overlay a recent C++/Kafka
market-stream trade when available, and read research from the C++ market API through the Nginx
proxy. Hosted builds can omit the API URL and read published documents from the public Supabase view.

The interface shows research dates and update times, distinguishes partial-day updates, and explains
forecast availability in plain language. Models that have not passed validation produce no forecast.
XLK has news coverage; other funds currently have market-only research. Article links cite sources.

Keyboard users can skip navigation, inspect selected chart controls, and open a recent-prices table
as an alternative to the chart. Prices can also be downloaded as CSV. Research never executes trades.

## Local development

Start the local backend stack with `docker compose -f backend/docker-compose.yml up -d`, copy
`.env.example` to `.env`, configure the provider keys, then run:

```sh
npm ci
npm run dev
```

- `VITE_FINNHUB_API_KEY`: quotes and fund metadata.
- `VITE_TWELVE_DATA_API_KEY`: historical prices.
- `VITE_SUPABASE_URL` and `VITE_SUPABASE_ANON_KEY`: read-only published research.
- `VITE_MARKET_API_BASE_URL`: C++ API root; local development and Compose use `/api/v1` through
  same-origin proxies. Leave it unset for the hosted Supabase research path.
- `VITE_MARKET_API_WS_URL`: market WebSocket path or full URL; local development and Compose use
  `/ws/v1/market` through same-origin proxies.
- `VITE_MARKET_API_PROXY_TARGET`: Vite-only proxy destination, defaulting to
  `http://localhost:8080`. Point this at another local API host when needed.

The Vite dev server proxies both `/api` and `/ws` to the C++ API. When the market API URL is not
configured, the live-market client stays offline instead of trying to connect to a local backend
from a hosted page.

Vite embeds these values in browser JavaScript. The Supabase anon key is publishable; never use
a service-role key. Provider keys embedded in the frontend are visible to visitors.

## Verify and deploy

```sh
npm run lint
npm run build
```

Vercel uses `frontend/` as its root; `vercel.json` builds the app and serves client routes.
Configure the variables above for each deployed environment. The hourly workflow publishes research
independently. A successful deployment of the frontend does not imply a successful research run.
