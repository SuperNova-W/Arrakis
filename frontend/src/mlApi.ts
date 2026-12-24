import { useEffect, useState } from 'react'

// Local Compose builds point this client at the C++ market API. Hosted builds
// can omit that setting and read the published research view from Supabase.
// Plain fetch keeps both read paths small and makes the local API's versioned
// response contract explicit.
const SUPABASE_URL = (import.meta.env.VITE_SUPABASE_URL ?? '').trim().replace(/\/$/, '')
const SUPABASE_ANON_KEY = (import.meta.env.VITE_SUPABASE_ANON_KEY ?? '').trim()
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

/** One row of `public_research_signal_latest`. */
interface SignalRow {
  trading_date: string
  generated_at: string
  run_kind: string
  model_validated: boolean
  document: MlPayload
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
  if (MARKET_API_BASE_URL) {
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
  if (!SUPABASE_URL || !SUPABASE_ANON_KEY) {
    throw new MlApiError(
      'VITE_SUPABASE_URL and VITE_SUPABASE_ANON_KEY are not configured for this build.',
      'NOT_CONFIGURED',
    )
  }

  const query = new URLSearchParams({
    symbol: `eq.${symbol}`,
    trading_date: latest ? `lte.${date}` : `eq.${date}`,
    select: 'trading_date,generated_at,run_kind,model_validated,document',
    limit: '1',
  })
  if (latest) query.set('order', 'trading_date.desc,generated_at.desc')
  const response = await fetch(`${SUPABASE_URL}/rest/v1/public_research_signal_latest?${query}`, {
    signal,
    headers: {
      apikey: SUPABASE_ANON_KEY,
      Authorization: `Bearer ${SUPABASE_ANON_KEY}`,
      Accept: 'application/json',
    },
    cache: 'no-cache',
  })

  if (!response.ok) {
    throw new MlApiError(
      `The research store returned HTTP ${response.status}.`,
      response.status === 401 || response.status === 403 ? 'ML_DATABASE_UNAVAILABLE' : 'UNKNOWN',
      response.status,
    )
  }

  const rows = await response.json().catch(() => null) as SignalRow[] | null
  const row = Array.isArray(rows) ? rows[0] : undefined
  if (!row) {
    throw new MlApiError(
      latest
        ? `No research document has been published on or before ${date} for ${symbol}.`
        : `No research document has been published for ${date}. Documents are generated on trading days only.`,
      'FEATURES_UNAVAILABLE',
      404,
    )
  }

  const document = row.document
  if (!document || document.symbol !== symbol || document.date !== row.trading_date ||
      (document.articles != null && !Array.isArray(document.articles))) {
    throw new MlApiError(`The research document for ${date} is malformed.`, 'FEATURES_UNAVAILABLE', response.status)
  }
  if (document.prediction && ((row.model_validated !== true && document.prediction_status !== 'experimental') ||
      !Number.isFinite(document.prediction.probability_positive_return) ||
      document.prediction.probability_positive_return < 0 || document.prediction.probability_positive_return > 1 ||
      !hasValidSignalStrength(document.prediction) ||
      !['Bullish', 'Neutral', 'Bearish'].includes(document.prediction.direction))) {
    throw new MlApiError('The published forecast could not be verified.', 'MODEL_UNAVAILABLE')
  }
  // Trust the indexed columns over the embedded copy: they are what the
  // pipeline wrote and what the view ordered by.
  return {
    ...document,
    articles: document.articles ?? [],
    generated_at: row.generated_at ?? document.generated_at,
    run_kind: row.run_kind ?? document.run_kind,
    signal_of_record: (row.run_kind ?? document.run_kind) === 'post_close',
    model_validated: row.model_validated ?? document.model_validated,
  }
}

function toError(error: unknown): MlApiError {
  if (error instanceof MlApiError) return error
  if (error instanceof DOMException && error.name === 'AbortError') return new MlApiError('The request was cancelled.', 'NETWORK_ERROR')
  return new MlApiError(error instanceof Error ? error.message : 'The research document could not be loaded.', 'NETWORK_ERROR')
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

  useEffect(() => {
    const controller = new AbortController()
    const timeout = window.setTimeout(() => controller.abort(), 20000)
    let cancelled = false

    void (async () => {
      try {
        const document = await fetchDocument(date, symbol, controller.signal, latest)
        if (cancelled || controller.signal.aborted) return
        const populated: EndpointState = { data: document, error: null }
        const prediction: EndpointState = document.prediction
          ? populated
          : {
              data: document,
              error: new MlApiError(
                document.prediction_error?.message
                  ?? 'No prediction is available for this date.',
                asErrorCode(document.prediction_error?.code),
                document.prediction_error?.http_status,
              ),
            }
        setResult({ key: requestKey, state: { loading: false, prediction, news: populated, insights: populated } })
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
