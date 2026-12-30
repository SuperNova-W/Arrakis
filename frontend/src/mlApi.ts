import { useEffect, useState } from 'react'

// Research documents come from the C++ market API, same-origin behind nginx or the Vite proxy.
const MARKET_API_BASE_URL = (import.meta.env.VITE_MARKET_API_BASE_URL ?? '').trim().replace(/\/$/, '')

export type MlErrorCode = 'MODEL_UNAVAILABLE' | 'NO_VALIDATED_MODEL' | 'FEATURE_SCHEMA_MISMATCH' | 'ML_DATABASE_UNAVAILABLE' | 'FEATURES_UNAVAILABLE' | 'INVALID_DATE' | 'NOT_CONFIGURED' | 'NETWORK_ERROR' | 'UNKNOWN'

export class MlApiError extends Error {
  readonly code: MlErrorCode
  readonly status?: number

  constructor(message: string, code: MlErrorCode, status?: number) {
    super(message)
    this.name = 'MlApiError'
    this.code = code
    this.status = status
  }
}

export interface MlPrediction {
  direction: 'Bullish' | 'Neutral' | 'Bearish' | string
  probability_positive_return: number
  threshold: number
  /** Absolute distance from the decision threshold; it is not calibrated confidence. */
  uncalibrated_signal_strength?: number
  model_id: string
}

export interface MlArticle {
  article_id: string
  source: string
  headline: string
  url?: string
  published_at: string
  sentiment_score: number
  positive_probability: number
  neutral_probability: number
  negative_probability: number
  entities?: string[]
  themes?: MlArticleTheme[]
}

export interface MlArticleTheme {
  theme: string
  label: string
  matched_terms: string[]
}

export interface MlSupportingTheme extends MlArticleTheme {
  article_count: number
  article_ids: string[]
  mean_sentiment_score: number
}

export interface MlFeatureSnapshot {
  schema?: string
  values?: number[]
}

/** Why no prediction is present. Absent when a validated model produced one. */
export interface MlPredictionError {
  code: string
  message: string
  http_status: number
}

export interface MlAffectedHolding {
  symbol: string
  weight_percent: number
  article_ids: string[]
}

export interface MlPayload {
  symbol: string
  date: string
  coverage_status: 'complete' | 'partial' | 'empty' | 'stale' | string
  feature_schema_hash: string
  latest_eligible_article?: string | null
  publication_cutoff?: string
  prediction?: MlPrediction
  prediction_error?: MlPredictionError | null
  dominant_themes?: string[]
  supporting_themes?: MlSupportingTheme[]
  theme_methodology_version?: string
  theme_coverage_status?: string
  mentioned_companies?: string[]
  affected_holdings?: {
    status: string
    effective_from?: string
    available_from?: string
    last_effective_from?: string
    last_available_from?: string
    symbol_mapping_complete?: boolean
    items: MlAffectedHolding[]
  }
  articles: MlArticle[]
  features?: MlFeatureSnapshot
  research_only_disclaimer: string
  // Provenance stamped by the publishing pipeline.
  generated_at?: string
  source_commit?: string
  model_validated?: boolean
  prediction_status?: 'experimental' | 'validated'
  pipeline_run?: string
  /**
   * 'post_close' is the signal of record: its news window covers the full
   * trading day, which is the distribution every training row was drawn from.
   * 'intraday' runs are point-in-time correct but see only part of the day's
   * news, so their features sit outside that distribution. The UI must label
   * them as provisional rather than presenting them as equivalent evidence.
   */
  run_kind?: 'intraday' | 'post_close' | string
  signal_of_record?: boolean
  window_start?: string | null
}

interface EndpointState {
  data: MlPayload | null
  error: MlApiError | null
}

interface MlState {
  loading: boolean
  prediction: EndpointState
  news: EndpointState
  insights: EndpointState
  refresh: () => void
}

const emptyState: Omit<MlState, 'refresh'> = {
  loading: true,
  prediction: { data: null, error: null },
  news: { data: null, error: null },
  insights: { data: null, error: null },
}

const SUPPORTED_CODES: MlErrorCode[] = ['MODEL_UNAVAILABLE', 'NO_VALIDATED_MODEL', 'FEATURE_SCHEMA_MISMATCH', 'ML_DATABASE_UNAVAILABLE', 'FEATURES_UNAVAILABLE', 'INVALID_DATE']

function asErrorCode(code: string | undefined): MlErrorCode {
  return SUPPORTED_CODES.includes(code as MlErrorCode) ? code as MlErrorCode : 'UNKNOWN'
}

function hasValidSignalStrength(prediction: MlPrediction) {
  const strength = prediction.uncalibrated_signal_strength
  return strength == null || (
    Number.isFinite(strength) && strength >= 0 && strength <= 1 &&
    Number.isFinite(prediction.threshold) &&
    Math.abs(strength - Math.abs(prediction.probability_positive_return - prediction.threshold)) <= 1e-12
  )
}

async function fetchDocument(date: string, symbol: string, signal: AbortSignal, latest: boolean): Promise<MlPayload> {
  if (!/^\d{4}-\d{2}-\d{2}$/.test(date)) {
    throw new MlApiError('Date must be formatted YYYY-MM-DD.', 'INVALID_DATE')
  }
  if (!MARKET_API_BASE_URL) {
    throw new MlApiError('VITE_MARKET_API_BASE_URL is not configured for this build.', 'NOT_CONFIGURED')
  }
  const query = new URLSearchParams({ date })
  if (latest) query.set('latest', 'true')
  const response = await fetch(
    `${MARKET_API_BASE_URL}/etfs/${encodeURIComponent(symbol)}/insights?${query}`,
    { signal, headers: { Accept: 'application/json' }, cache: 'no-cache' },
  )
  const payload = await response.json().catch(() => null) as (MlPayload & {
    error?: { code?: string; message?: string }
  }) | null
  if (!response.ok) {
    throw new MlApiError(
      payload?.error?.message ?? `The market API returned HTTP ${response.status}.`,
      asErrorCode(payload?.error?.code),
      response.status,
    )
  }
  const document = payload
  if (!document || document.symbol !== symbol || !/^\d{4}-\d{2}-\d{2}$/.test(document.date) ||
      (latest ? document.date > date : document.date !== date) ||
      typeof document.feature_schema_hash !== 'string' || !Array.isArray(document.articles)) {
    throw new MlApiError('The market API returned a malformed research document.', 'FEATURES_UNAVAILABLE', response.status)
  }
  if (document.prediction && ((document.model_validated !== true && document.prediction_status !== 'experimental') ||
      !Number.isFinite(document.prediction.probability_positive_return) ||
      document.prediction.probability_positive_return < 0 || document.prediction.probability_positive_return > 1 ||
      !hasValidSignalStrength(document.prediction) ||
      !['Bullish', 'Neutral', 'Bearish'].includes(document.prediction.direction))) {
    throw new MlApiError('The market API forecast could not be verified.', 'MODEL_UNAVAILABLE')
  }
  return { ...document, articles: document.articles ?? [] }
}

function toError(error: unknown): MlApiError {
  if (error instanceof MlApiError) return error
  if (error instanceof DOMException && error.name === 'AbortError') return new MlApiError('The request was cancelled.', 'NETWORK_ERROR')
  return new MlApiError(error instanceof Error ? error.message : 'The research document could not be loaded.', 'NETWORK_ERROR')
}

const REFRESH_INTERVAL_MS = 60_000

function toState(document: MlPayload): Omit<MlState, 'refresh'> {
  const populated: EndpointState = { data: document, error: null }
  const prediction: EndpointState = document.prediction
    ? populated
    : {
        data: document,
        error: new MlApiError(
          document.prediction_error?.message ?? 'No prediction is available for this date.',
          asErrorCode(document.prediction_error?.code),
          document.prediction_error?.http_status,
        ),
      }
  return { loading: false, prediction, news: populated, insights: populated }
}

/**
 * Loads a published research document and projects it onto the three slots the
 * UI expects. With `latest` enabled, it returns the most recent document on or
 * before `date`, which lets ETF detail pages show the last batch run on
 * weekends and holidays. The prediction slot carries an error whenever the
 * document has no prediction, which is the normal state while the model gate
 * is closed and is what drives the "No validated model" panel.
 */
export function useMlRecommendation(date: string, symbol = 'XLK', latest = false): MlState {
  const [refreshKey, setRefreshKey] = useState(0)
  // Key completed responses to the selection that requested them. Otherwise
  // switching ETFs briefly displays the previous ETF's forecast under the new name.
  const requestKey = `${symbol}:${date}:${latest}:${refreshKey}`
  const [result, setResult] = useState<{ key: string; state: Omit<MlState, 'refresh'> } | null>(null)

  // Pick up new intraday predictions without clearing the one on screen. A failed
  // background check keeps the last good result; its timestamp shows its age.
  useEffect(() => {
    if (!latest) return
    const controller = new AbortController()
    const timer = window.setInterval(() => {
      if (window.document.visibilityState === 'hidden') return
      fetchDocument(date, symbol, controller.signal, latest)
        .then(payload => { if (!controller.signal.aborted) setResult({ key: requestKey, state: toState(payload) }) })
        .catch(() => undefined)
    }, REFRESH_INTERVAL_MS)
    return () => { window.clearInterval(timer); controller.abort() }
  }, [date, latest, requestKey, symbol])

  useEffect(() => {
    const controller = new AbortController()
    const timeout = window.setTimeout(() => controller.abort(), 20000)
    let cancelled = false

    void (async () => {
      try {
        const document = await fetchDocument(date, symbol, controller.signal, latest)
        if (cancelled || controller.signal.aborted) return
        setResult({ key: requestKey, state: toState(document) })
      } catch (error) {
        if (cancelled) return
        const failure: EndpointState = { data: null, error: toError(error) }
        setResult({ key: requestKey, state: { loading: false, prediction: failure, news: failure, insights: failure } })
      } finally {
        window.clearTimeout(timeout)
      }
    })()

    return () => { cancelled = true; window.clearTimeout(timeout); controller.abort() }
  }, [date, latest, requestKey, symbol])

  return { ...(result?.key === requestKey ? result.state : emptyState), refresh: () => setRefreshKey(value => value + 1) }
}
