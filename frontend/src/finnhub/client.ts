import { cacheIsFresh, readCache, writeCache } from './cache'
import { PRICES_URL } from './prices'
import type { Quote } from './types'

const MAX_CONCURRENT_REQUESTS = 3

type QueueItem = {
  run: () => Promise<void>
  signal?: AbortSignal
}

const queue: QueueItem[] = []
let activeRequests = 0
const inFlight = new Map<string, Promise<unknown>>()

export class FinnhubError extends Error {
  constructor(
    message: string,
    readonly code: 'NOT_CONFIGURED' | 'UNAUTHORIZED' | 'RATE_LIMITED' | 'NO_DATA' | 'ENTITLEMENT' | 'NETWORK' | 'INVALID_RESPONSE',
    readonly status = 0,
  ) {
    super(message)
    this.name = 'FinnhubError'
  }
}

function drainQueue() {
  while (activeRequests < MAX_CONCURRENT_REQUESTS && queue.length) {
    const item = queue.shift()
    if (!item || item.signal?.aborted) continue
    activeRequests += 1
    void item.run().finally(() => {
      activeRequests -= 1
      drainQueue()
    })
  }
}

function schedule<T>(operation: () => Promise<T>, signal?: AbortSignal): Promise<T> {
  return new Promise((resolve, reject) => {
    if (signal?.aborted) {
      reject(new DOMException('Request aborted', 'AbortError'))
      return
    }
    queue.push({
      signal,
      run: async () => {
        try {
          resolve(await operation())
        } catch (error) {
          reject(error)
        }
      },
    })
    drainQueue()
  })
}

function responseError(status: number, body: unknown) {
  const message = typeof body === 'object' && body && 'error' in body
    ? String((body as { error?: unknown }).error)
    : ''
  if (status === 401 || status === 403) {
    return new FinnhubError(message || 'Finnhub rejected this request.', status === 403 ? 'ENTITLEMENT' : 'UNAUTHORIZED', status)
  }
  if (status === 429) return new FinnhubError('Finnhub rate limit reached. Wait before refreshing.', 'RATE_LIMITED', status)
  return new FinnhubError(message || `Finnhub request failed with HTTP ${status}.`, 'NETWORK', status)
}

async function request<T>(
  key: string,
  path: string,
  ttlMs: number,
  signal?: AbortSignal,
  allowStale = true,
): Promise<{ value: T; cached: boolean; stale: boolean }> {
  if (!PRICES_URL) throw new FinnhubError('Finnhub market data is not configured for this deployment.', 'NOT_CONFIGURED')
  const cached = await readCache<T>(key)
  if (cached && cacheIsFresh(cached)) return { value: cached.value, cached: true, stale: false }
  const existing = inFlight.get(key) as Promise<{ value: T; cached: boolean; stale: boolean }> | undefined
  if (existing) return existing

  const operation = schedule(async () => {
    try {
      const response = await fetch(`${PRICES_URL}${path}`, { signal, headers: { Accept: 'application/json' } })
      const body = await response.json().catch(() => null)
      if (!response.ok) throw responseError(response.status, body)
      if (typeof body === 'object' && body && 'error' in body) {
        const message = String((body as { error?: unknown }).error ?? 'Finnhub rejected this request.')
        if (message.toLowerCase().includes('access') || message.toLowerCase().includes('premium')) {
          throw new FinnhubError(message, 'ENTITLEMENT', response.status)
        }
        if (message.toLowerCase().includes('limit')) {
          throw new FinnhubError(message, 'RATE_LIMITED', response.status)
        }
        throw new FinnhubError(message, 'INVALID_RESPONSE', response.status)
      }
      await writeCache(key, body as T, ttlMs)
      return { value: body as T, cached: false, stale: false }
    } catch (error) {
      if (
        cached
        && allowStale
        && error instanceof FinnhubError
        && (error.code === 'NETWORK' || error.code === 'RATE_LIMITED')
      ) {
        return { value: cached.value, cached: true, stale: true }
      }
      if (error instanceof FinnhubError || error instanceof DOMException) throw error
      if (cached && allowStale) return { value: cached.value, cached: true, stale: true }
      throw new FinnhubError(error instanceof Error ? error.message : 'Unable to reach Finnhub.', 'NETWORK')
    }
  }, signal)
  inFlight.set(key, operation)
  try {
    return await operation
  } finally {
    inFlight.delete(key)
  }
}

type RawQuote = { c?: number; d?: number; dp?: number; h?: number; l?: number; o?: number; pc?: number; t?: number }

export async function getQuote(symbol: string, signal?: AbortSignal) {
  const response = await request<RawQuote>(`quote:${symbol}`, `/quote/${symbol}`, 60_000, signal)
  const raw = response.value
  if (![raw.c, raw.h, raw.l, raw.o, raw.pc, raw.t].every(value => typeof value === 'number')) {
    throw new FinnhubError(`Finnhub returned an incomplete quote for ${symbol}.`, 'INVALID_RESPONSE')
  }
  const quote: Quote = {
    current: raw.c!,
    change: raw.d ?? raw.c! - raw.pc!,
    changePercent: raw.dp ?? (raw.pc ? (raw.c! / raw.pc - 1) * 100 : 0),
    high: raw.h!,
    low: raw.l!,
    open: raw.o!,
    previousClose: raw.pc!,
    timestamp: raw.t!,
  }
  return { ...response, value: quote }
}
