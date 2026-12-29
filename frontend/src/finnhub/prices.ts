// Prices come through our own gateway, which holds the provider keys. Nothing secret is in this bundle.
const API_URL = (import.meta.env.VITE_MARKET_API_BASE_URL ?? '').trim().replace(/\/$/, '')

export const PRICES_URL = API_URL ? `${API_URL}/prices` : ''
