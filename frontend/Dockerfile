FROM node:22-alpine@sha256:1314fb30ec37592d5845e5a160d522c0e680972aa534549940b8d73bde88481a AS builder
WORKDIR /workspace/frontend
ARG VITE_MARKET_API_BASE_URL=""
ARG VITE_MARKET_API_WS_URL=""
ARG VITE_FINNHUB_API_KEY=""
ARG VITE_TWELVE_DATA_API_KEY=""
ARG VITE_SUPABASE_URL=""
ARG VITE_SUPABASE_ANON_KEY=""
ENV VITE_MARKET_API_BASE_URL=$VITE_MARKET_API_BASE_URL \
    VITE_MARKET_API_WS_URL=$VITE_MARKET_API_WS_URL \
    VITE_FINNHUB_API_KEY=$VITE_FINNHUB_API_KEY \
    VITE_TWELVE_DATA_API_KEY=$VITE_TWELVE_DATA_API_KEY \
    VITE_SUPABASE_URL=$VITE_SUPABASE_URL \
    VITE_SUPABASE_ANON_KEY=$VITE_SUPABASE_ANON_KEY
COPY frontend/package*.json ./
RUN npm ci
COPY frontend/ ./
COPY backend/models/finbert/manifest.json /workspace/backend/models/finbert/manifest.json
COPY backend/deploy/news_models/ /workspace/backend/deploy/news_models/
RUN npm run build

FROM nginx:1.27-alpine@sha256:65645c7bb6a0661892a8b03b89d0743208a18dd2f3f17a54ef4b76fb8e2f2a10
COPY --from=builder /workspace/frontend/dist /usr/share/nginx/html
COPY frontend/nginx.conf /etc/nginx/conf.d/default.conf
EXPOSE 80
