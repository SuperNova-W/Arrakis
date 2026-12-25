import { useMemo, useState } from 'react'
import {
  Activity,
  AlertTriangle,
  BarChart3,
  ChevronRight,
  Database,
  Download,
  BookOpen,
  ArrowUpRight,
  ShieldCheck,
  RefreshCw,
  WifiOff,
} from 'lucide-react'
import FinnhubChart from './components/FinnhubChart'
import { ETF_UNIVERSE, findEtf, type EtfDefinition } from './etfUniverse'
import { FinnhubError } from './finnhub/client'
import { calculateStatistics } from './finnhub/indicators'
import { configuredFinnhubKey } from './finnhub/key'
import { useFinnhubProfile, useFinnhubQuote, useIndicators } from './finnhub/hooks'
import { useLiveMarket } from './liveMarket/hooks'
import type { Candle, ChartRange, ChartStyle, IndicatorKey, Quote } from './finnhub/types'
import { TwelveDataError } from './twelveData/client'
import { useTwelveDataCandles } from './twelveData/hooks'
import { twelveDataRangeRequest } from './twelveData/ranges'
import { MlApiError, useMlRecommendation, type MlPayload, type MlPrediction } from './mlApi'
import { SECTOR_SIGNAL_MODELS, XLK_SIGNAL_MODEL, type SignalModel } from './mlPipeline'

const TWELVE_DATA_API_KEY = (import.meta.env.VITE_TWELVE_DATA_API_KEY ?? '').trim()

const RANGES: ChartRange[] = ['1D', '5D', '1M', '3M', '6M', 'YTD', '1Y', '5Y', 'MAX']
const INDICATORS: Array<{ key: IndicatorKey; label: string; kind: 'overlay' | 'pane' }> = [
  { key: 'sma20', label: 'SMA 20', kind: 'overlay' },
  { key: 'sma50', label: 'SMA 50', kind: 'overlay' },
  { key: 'sma200', label: 'SMA 200', kind: 'overlay' },
  { key: 'ema20', label: 'EMA 20', kind: 'overlay' },
  { key: 'bollinger', label: 'Bollinger', kind: 'overlay' },
  { key: 'rsi', label: 'RSI 14', kind: 'pane' },
  { key: 'macd', label: 'MACD', kind: 'pane' },
]

function Link({ to, children, className = '' }: { to: string; children: React.ReactNode; className?: string }) {
  return <a className={className} href={to}>{children}</a>
}

function NavLink({ to, children }: { to: string; children: React.ReactNode }) {
  const dashboardPath = window.location.pathname === '/' || window.location.pathname === '/recommendation'
  const active = to === '/' ? dashboardPath : window.location.pathname.startsWith(to)
  return <a className={active ? 'active' : ''} aria-current={active ? 'page' : undefined} href={to}>{children}</a>
}

function formatPrice(value?: number | null) {
  return value == null || !Number.isFinite(value) ? '—' : `$${value.toFixed(2)}`
}

function formatNumber(value?: number | null) {
  return value == null || !Number.isFinite(value) ? '—' : Math.round(value).toLocaleString()
}

function formatPercent(value?: number | null) {
  return value == null || !Number.isFinite(value) ? '—' : `${value >= 0 ? '+' : ''}${value.toFixed(2)}%`
}

function formatTimestamp(seconds?: number | null) {
  return seconds ? new Date(seconds * 1000).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : '—'
}

function marketStatus() {
  const parts = new Intl.DateTimeFormat('en-US', {
    timeZone: 'America/New_York',
    weekday: 'short',
    hour: '2-digit',
    minute: '2-digit',
    hour12: false,
  }).formatToParts(new Date())
  const weekday = parts.find(part => part.type === 'weekday')?.value ?? ''
  const hour = Number(parts.find(part => part.type === 'hour')?.value ?? 0)
  const minute = Number(parts.find(part => part.type === 'minute')?.value ?? 0)
  const clock = hour * 60 + minute
  const open = !['Sat', 'Sun'].includes(weekday) && clock >= 570 && clock < 960
  return open ? 'Market open' : 'Market closed'
}

function Shell({ children }: { children: React.ReactNode }) {
  return <div className="app-shell">
    <a className="skip-link" href="#main-content">Skip to content</a>
    <header className="site-header">
      <Link to="/" className="brand"><span className="brand-mark"><ArrowUpRight size={25} strokeWidth={3}/></span><span>ARRAKIS</span></Link>
      <nav className="top-nav" aria-label="Primary navigation">
        <NavLink to="/">OVERVIEW</NavLink>
        <a href="/#sectors">SECTORS</a>
        <a href="/#context">MARKET CONTEXT</a>
      </nav>
    </header>
    <main id="main-content" tabIndex={-1}>{children}</main>
    <footer className="site-footer"><Link to="/" className="brand">ARRAKIS<span className="footer-dot"/></Link><p>Independent research. Informed perspective.</p><div><ShieldCheck size={17}/><span>Research only. Not investment advice. No trades are executed.</span></div></footer>
  </div>
}

function Topbar({ eyebrow, title, children }: { eyebrow: string; title: string; children?: React.ReactNode }) {
  return <div className="topbar"><div><div className="eyebrow">{eyebrow}</div><h1>{title}</h1></div><div className="topbar-actions">{children}</div></div>
}

function FinnhubErrorState({ error, retry, compact = false, provider = 'Finnhub' }: { error: FinnhubError | TwelveDataError; retry?: () => void; compact?: boolean; provider?: string }) {
  const title = error.code === 'RATE_LIMITED' ? 'Prices are taking longer to update'
    : error.code === 'ENTITLEMENT' ? 'This information is not available'
    : error.code === 'NO_DATA' ? 'No prices for this period' : 'Prices are temporarily unavailable'
  const message = error.code === 'RATE_LIMITED' ? 'Please wait a minute, then try again.'
    : error.code === 'ENTITLEMENT' ? 'Our data provider does not currently supply this information for this fund.'
    : error.code === 'NO_DATA' ? 'Try choosing a different date range.' : 'We could not load the latest prices. Please try again shortly.'
  return <div role="status" className={`panel empty-state finnhub-error ${compact ? 'compact' : ''}`}>
    <WifiOff size={20}/><div><h2>{title}</h2><p>{message}</p><small>Source: {provider}</small>{retry && <button className="outline-btn" onClick={retry}><RefreshCw size={14}/> Try again</button>}</div>
  </div>
}

function MiniPriceChart({ symbol, quote }: { symbol: string; quote: Quote | null }) {
  if (!quote) return <div className="mini-chart mini-chart-empty">Day range unavailable</div>
  const position = quote.high === quote.low ? 50 : Math.max(0, Math.min(100, (quote.current - quote.low) / (quote.high - quote.low) * 100))
  return <div className="mini-chart" role="img" aria-label={symbol + ' current price ' + formatPrice(quote.current) + ' within today’s range of ' + formatPrice(quote.low) + ' to ' + formatPrice(quote.high)}>
    <div className="day-range-track"><i style={{ left: position + '%' }}/></div>
    <div className="mini-chart-label"><span>Day low</span><span>Current price in range</span><span>Day high</span></div>
  </div>
}

// PostgreSQL text such as "2026-12-24 21:05:00.1+00" is not valid ISO in every browser.
function parseServerTime(value: string | undefined) {
  if (!value) return null
  const parsed = new Date(value.replace(' ', 'T').replace(/([+-]\d{2})$/, '$1:00'))
  return Number.isNaN(parsed.getTime()) ? null : parsed
}

function TileRecommendation({ symbol }: { symbol: string }) {
  const ml = useMlRecommendation(currentMarketDate(), symbol, true)
  const document = ml.news.data ?? ml.insights.data ?? ml.prediction.data
  const prediction = document?.prediction
  if (ml.loading && !document) return <div className="tile-recommendation" aria-live="polite"><span className="tile-recommendation-label">Research signal</span><span className="tile-recommendation-loading">Loading…</span></div>
  if (!prediction) return <div className="tile-recommendation tile-recommendation-empty"><span className="tile-recommendation-label">Research signal</span><b>Not available yet</b><small>{document?.date ? `Last update · ${document.date}` : 'Research is still collecting data'}</small></div>
  const probability = prediction.probability_positive_return
  const validated = document?.model_validated === true
  const updated = parseServerTime(document?.generated_at)
  return <div className="tile-recommendation">
    <div className="tile-recommendation-head"><span className="tile-recommendation-label">Research signal</span><span className={`signal-pill ${prediction.direction.toLowerCase()}`}>{prediction.direction}</span></div>
    <span className={`ml-status tile-recommendation-status ${validated ? 'validated' : ''}`}>{validated ? 'Validated model' : 'Experimental · research only'}</span>
    <div className="tile-recommendation-probability"><strong>{(probability * 100).toFixed(1)}%</strong><span>model probability estimate</span></div>
    {!validated && <small>This is not a calibrated confidence score.</small>}
    {updated && <small>{document?.run_kind === 'intraday' ? 'Live' : 'After close'} · updated {updated.toLocaleString([], { month: 'short', day: 'numeric', hour: 'numeric', minute: '2-digit' })}</small>}
    <div className="tile-recommendation-bar" aria-hidden="true"><i style={{ width: `${probability * 100}%` }}/></div>
  </div>
}

function QuoteCard({ etf, apiKey }: { etf: EtfDefinition; apiKey: string }) {
  const quote = useFinnhubQuote(etf.symbol, apiKey)
  const live = useLiveMarket(etf.symbol)
  const liveCurrent = live.status === 'live' && live.lastTradeFresh
    ? live.lastTrade?.price
    : undefined
  const current = liveCurrent ?? quote.data?.current
  const changePercent = liveCurrent != null && quote.data
    ? (liveCurrent / quote.data.previousClose - 1) * 100
    : quote.data?.changePercent
  const displayedQuote = quote.data && liveCurrent != null
    ? { ...quote.data, current: liveCurrent, change: liveCurrent - quote.data.previousClose, changePercent: changePercent ?? quote.data.changePercent }
    : quote.data
  const hasCurrent = current != null && Number.isFinite(current)
  const updatedAt = liveCurrent != null && live.lastTrade
    ? new Date(live.lastTrade.timestamp).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' })
    : formatTimestamp(quote.data?.timestamp)
  return <Link to={`/etfs/${etf.symbol}`} className="etf-card">
    <div className="etf-card-top"><div><b className="ticker">{etf.symbol}</b><span>{etf.name}</span></div><span className="fund-arrow"><ArrowUpRight size={21}/></span></div>
    {!hasCurrent && quote.loading ? <div className="quote-skeleton"/> : !hasCurrent && quote.error ? <div className="quote-error"><span>Price unavailable</span><small>Open for details</small></div> : <div className="etf-price"><strong>{formatPrice(current)}</strong><span className={(changePercent ?? 0) >= 0 ? 'positive' : 'negative'}>{formatPercent(changePercent)}</span></div>}
    <div className="quote-range"><span>Day range</span><b>{formatPrice(quote.data?.low)} – {formatPrice(quote.data?.high)}</b></div>
    <MiniPriceChart symbol={etf.symbol} quote={displayedQuote}/>
    <TileRecommendation symbol={etf.symbol}/>
    <div className="etf-card-foot"><span>{liveCurrent != null ? 'Kafka live' : quote.cached ? 'Last available' : 'As of'} · {updatedAt}</span><ChevronRight size={15}/></div>
  </Link>
}

function Dashboard({ apiKey }: { apiKey: string }) {
  const sectors = ETF_UNIVERSE.filter(etf => etf.category === 'sector')
  const contexts = ETF_UNIVERSE.filter(etf => etf.category === 'context')
  return <>
    <section className="market-intro" aria-labelledby="overview-title">
      <div className="intro-meta"><span className="eyebrow">ETF RESEARCH / MARKET OVERVIEW</span><span className="session-status"><span/>{marketStatus()} · regular US hours</span></div>
      <div className="intro-main"><h1 id="overview-title">THE MARKET.<br/><span>IN PERSPECTIVE.</span></h1></div>
    </section>
    <EtfSection id="sectors" number="01" title="Sector by sector." description="Explore the industries moving the market." items={sectors} apiKey={apiKey}/>
    <EtfSection id="context" number="02" title="The wider picture." description="Equities, bonds, and commodities in context." items={contexts} apiKey={apiKey}/>
    <div className="data-note"><Activity size={16}/><span>Quotes supplied by Finnhub. Each fund shows its latest available research; unavailable forecasts are never estimated.</span></div>
  </>
}

function EtfSection({ id, number, title, description, items, apiKey }: { id: string; number: string; title: string; description: string; items: EtfDefinition[]; apiKey: string }) {
  return <section id={id} className="etf-group"><div className="section-heading"><div><span className="section-number">{number} /</span><h2>{title}</h2><p>{description}</p></div><span className="fund-count">{items.length} FUNDS <ArrowUpRight size={16}/></span></div><div className="etf-grid">{items.map(etf => <QuoteCard key={etf.symbol} etf={etf} apiKey={apiKey}/>)}</div></section>
}

function csvDownload(symbol: string, candles: Candle[]) {
  const rows = ['timestamp,open,high,low,close,volume', ...candles.map(candle => `${new Date(candle.time * 1000).toISOString()},${candle.open},${candle.high},${candle.low},${candle.close},${candle.volume}`)]
  const blob = new Blob([rows.join('\n')], { type: 'text/csv' })
  const url = URL.createObjectURL(blob)
  const anchor = document.createElement('a')
  anchor.href = url
  anchor.download = `${symbol}-finnhub-bars.csv`
  anchor.click()
  URL.revokeObjectURL(url)
}

const easternClock = new Intl.DateTimeFormat('en-CA', {
  timeZone: 'America/New_York',
  year: 'numeric',
  month: '2-digit',
  day: '2-digit',
  hour: '2-digit',
  minute: '2-digit',
  hourCycle: 'h23',
})

function visibleCandles(candles: Candle[], range: ChartRange, extendedHours: boolean) {
  let visible = candles
  if (!extendedHours && (range === '1D' || range === '5D' || range === '1M' || range === '3M')) {
    visible = candles.filter(candle => {
      const parts = Object.fromEntries(easternClock.formatToParts(candle.time * 1000).map(part => [part.type, part.value]))
      const minutes = Number(parts.hour) * 60 + Number(parts.minute)
      return minutes >= 9 * 60 + 30 && minutes <= 16 * 60
    })
  }
  if (range !== '1D' && range !== '5D') return visible
  const tradingDates = [...new Set(visible.map(candle => easternClock.format(candle.time * 1000).slice(0, 10)))].slice(range === '1D' ? -1 : -5)
  const allowedDates = new Set(tradingDates)
  return visible.filter(candle => allowedDates.has(easternClock.format(candle.time * 1000).slice(0, 10)))
}

function currentMarketDate() {
  const parts = Object.fromEntries(easternClock.formatToParts(new Date()).map(part => [part.type, part.value]))
  return `${parts.year}-${parts.month}-${parts.day}`
}

type BatchInferenceStatus = {
  tone: 'checking' | 'available' | 'gated' | 'unavailable'
  label: string
}

function batchInferenceStatus(state: ReturnType<typeof useMlRecommendation>): BatchInferenceStatus {
  const document = state.news.data ?? state.prediction.data
  if (state.loading) return { tone: 'checking', label: 'Checking' }
  if (!document) return { tone: 'unavailable', label: 'No update available' }
  if (document.prediction) return { tone: 'available', label: `${document.prediction.direction} · ${document.date}` }
  if (state.prediction.error?.code === 'NO_VALIDATED_MODEL') {
    return { tone: 'gated', label: `Forecast not yet available · ${document.date}` }
  }
  return { tone: 'gated', label: `Updated · ${document.date}` }
}

function featureValue(document: MlPayload | null, name: string, model = XLK_SIGNAL_MODEL) {
  const combinedIndex = model.featureNames.indexOf(name)
  const values = document?.features?.values
  const isCombinedSnapshot = (values?.length ?? 0) >= model.featureNames.length
  const index = isCombinedSnapshot
    ? combinedIndex
    : combinedIndex >= model.marketFeatureCount
      ? combinedIndex - model.marketFeatureCount
      : -1
  const value = index >= 0 ? values?.[index] : undefined
  return value != null && Number.isFinite(value) ? value : null
}

function averageArticleValue(document: MlPayload | null, key: 'positive_probability' | 'neutral_probability' | 'negative_probability' | 'sentiment_score') {
  const articles = document?.articles ?? []
  if (!articles.length) return null
  const values = articles.map(article => article[key]).filter(value => Number.isFinite(value))
  if (!values.length) return null
  return values.reduce((sum, value) => sum + value, 0) / values.length
}

function formatRatio(value: number | null) {
  return value == null || !Number.isFinite(value) ? '—' : `${(value * 100).toFixed(1)}%`
}

function formatScore(value: number | null) {
  return value == null || !Number.isFinite(value) ? '—' : `${value >= 0 ? '+' : ''}${value.toFixed(2)}`
}

function formatCoverage(value?: string) {
  return value ? value.charAt(0).toUpperCase() + value.slice(1) : '—'
}

function formatDateRange(start: string, end: string) {
  const format = (value: string) => new Date(`${value}T12:00:00Z`).toLocaleDateString([], { month: 'short', year: 'numeric' })
  return `${format(start)} – ${format(end)}`
}

function ModelStat({ label, value }: { label: string; value: string }) {
  return <div className="ml-stat"><span>{label}</span><strong>{value}</strong></div>
}

function MlSignalSection({ symbol, model, document, prediction }: { symbol: string; model: SignalModel; document: MlPayload | null; prediction?: MlPrediction }) {
  const [showAllArticles, setShowAllArticles] = useState(false)
  const articles = document?.articles ?? []
  const articleCount = featureValue(document, 'article_count', model) ?? (articles.length || null)
  const positiveTone = featureValue(document, 'positive_proportion', model) ?? averageArticleValue(document, 'positive_probability')
  const neutralTone = featureValue(document, 'neutral_proportion', model) ?? averageArticleValue(document, 'neutral_probability')
  const negativeTone = featureValue(document, 'negative_proportion', model) ?? averageArticleValue(document, 'negative_probability')
  const averageTone = featureValue(document, 'average_sentiment', model) ?? averageArticleValue(document, 'sentiment_score')
  const freshness = featureValue(document, 'news_freshness_hours', model)
  const probability = prediction?.probability_positive_return ?? null
  const validated = document?.model_validated === true
  const status = validated ? 'Validated model' : 'Experimental · research only'

  return <section className="ml-signal-section" aria-labelledby="ml-signal-title">
    <div className="ml-section-heading">
      <div><div className="eyebrow">MODEL SIGNAL</div><h2 id="ml-signal-title">Signal detail</h2><p>Live output, current evidence, and historical checks for {symbol}.</p></div>
      <span className={`ml-status ${validated ? 'validated' : ''}`}>{status}</span>
    </div>

    <div className="ml-signal-grid">
      <div className="panel ml-signal-current">
        <div className="panel-head"><div><div className="eyebrow">MODEL ESTIMATE</div><h3>{prediction?.direction ?? (document ? 'No estimate' : 'Checking')}</h3><small>Gradient-boosted model · {model.signalModel}</small></div><span>{document?.date ?? '—'}</span></div>
        <div className="ml-signal-probability"><strong>{formatRatio(probability)}</strong><span>estimated probability of a higher close</span></div>
        {!validated && <p className="ml-estimate-note">Experimental research output. This probability is not a validated or calibrated confidence score.</p>}
        <div className="confidence-track" aria-hidden="true"><i style={{ width: `${(probability ?? 0) * 100}%` }}/></div>
        <div className="ml-stat-grid">
          <ModelStat label="Decision level" value={prediction ? formatRatio(prediction.threshold) : '—'}/>
          <ModelStat label="Uncalibrated strength" value={prediction ? formatRatio(prediction.uncalibrated_signal_strength ?? Math.abs(prediction.probability_positive_return - prediction.threshold)) : '—'}/>
          <ModelStat label="News articles" value={articleCount == null ? '—' : formatNumber(articleCount)}/>
          <ModelStat label="Coverage" value={formatCoverage(document?.coverage_status)}/>
          <ModelStat label="Signal date" value={document?.date ?? '—'}/>
        </div>
        {prediction && <small className="ml-strength-note">Absolute distance from the decision level; not calibrated confidence.</small>}
      </div>

      <div className="panel ml-language-panel">
        <div className="panel-head"><div><div className="eyebrow">NEWS TONE</div><h3>Article tone</h3></div><span>{articleCount == null ? '—' : `${model.languageModel} · ${formatNumber(articleCount)} analysed`}</span></div>
        <div className="ml-stat-grid ml-tone-grid">
          <ModelStat label="Positive tone" value={formatRatio(positiveTone)}/>
          <ModelStat label="Neutral tone" value={formatRatio(neutralTone)}/>
          <ModelStat label="Negative tone" value={formatRatio(negativeTone)}/>
          <ModelStat label="Average tone" value={formatScore(averageTone)}/>
          <ModelStat label="News freshness" value={freshness == null ? '—' : `${freshness.toFixed(1)} h`}/>
          <ModelStat label="Latest article" value={document?.latest_eligible_article ? new Date(document.latest_eligible_article).toLocaleDateString([], { month: 'short', day: 'numeric' }) : '—'}/>
        </div>
      </div>
    </div>

    <div className="ml-signal-grid ml-signal-grid-lower">
      <div className="panel ml-input-panel">
        <div className="eyebrow">WHAT SHAPED THE ESTIMATE</div><h3>{model.featureNames.length} measured inputs</h3>
        <div className="ml-input-list">
          <div><span>Market and price context</span><strong>{model.marketFeatureCount}</strong><small>Returns, volatility, volume, and market comparison</small></div>
          <div><span>News and language</span><strong>{model.newsFeatureCount}</strong><small>Tone, novelty, coverage, freshness, and text representation</small></div>
        </div>
      </div>

      <div className="panel ml-evaluation-panel">
        <div className="panel-head"><div><div className="eyebrow">HISTORICAL CHECK</div><h3>Chronological hold-out</h3></div><span>{formatDateRange(model.testStart, model.testEnd)}</span></div>
        <div className="ml-stat-grid ml-evaluation-grid">
          <ModelStat label="Held-out ROC AUC" value={model.testAuc.toFixed(3)}/>
          <ModelStat label="Held-out accuracy" value={formatRatio(model.testAccuracy)}/>
          <ModelStat label="Held-out log loss" value={model.testLogLoss.toFixed(3)}/>
          <ModelStat label="Held-out observations" value={formatNumber(model.testRows)}/>
          <ModelStat label="Training observations" value={formatNumber(model.trainingRows)}/>
          <ModelStat label="Validation observations" value={formatNumber(model.validationRows)}/>
        </div>
        <div className="ml-evaluation-baseline" role="note">
          <strong>Majority-class accuracy baseline · {formatRatio(model.testMajorityBaselineAccuracy)}</strong>
          <span>An always-majority prediction would achieve this accuracy over the same test window.</span>
        </div>
        <div className="ml-periods"><span>Validation · {formatDateRange(model.validationStart, model.validationEnd)}</span><span>Test · {formatDateRange(model.testStart, model.testEnd)}</span></div>
      </div>
    </div>

    {document && <div className="ml-evidence-grid" role="group" aria-label={`${symbol} supporting evidence`}>
      <div className="panel ml-evidence-panel">
        <div className="panel-head"><div><div className="eyebrow">SOURCE MATERIAL</div><h3>Supporting articles</h3></div><span>{articles.length} cited</span></div>
        {articles.length ? <div className="news-list">
          {articles.slice(0, showAllArticles ? undefined : 8).map(article => <article id={`article-${encodeURIComponent(article.article_id)}`} className="news-item" key={article.article_id}>
            <div>
              {article.url && /^https?:\/\//i.test(article.url) ? <a href={article.url} target="_blank" rel="noopener noreferrer"><b>{article.headline}</b><span className="sr-only"> (opens in a new tab)</span></a> : <b>{article.headline}</b>}
              <small>{article.source} · <time dateTime={article.published_at}>{new Date(article.published_at).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' })}</time></small>
              {!!article.entities?.length && <small>Companies mentioned: {article.entities.join(', ')}</small>}
              {!!article.themes?.length && <small className="article-theme-evidence">Theme evidence: {article.themes.map(theme => `${theme.label} (${theme.matched_terms.join(', ')})`).join(' · ')}</small>}
            </div>
            <span className={article.sentiment_score > 0.1 ? 'positive' : article.sentiment_score < -0.1 ? 'negative' : ''}>{article.sentiment_score > 0.1 ? 'Positive tone' : article.sentiment_score < -0.1 ? 'Negative tone' : 'Mixed tone'}</span>
          </article>)}
        </div> : <p className="news-explanation">No eligible articles were returned for this update.</p>}
        {articles.length > 8 && <button className="outline-btn" aria-expanded={showAllArticles} onClick={() => setShowAllArticles(value => !value)}>{showAllArticles ? 'Show fewer articles' : `Show all ${articles.length} articles`}</button>}
        {!!articles.length && <p className="news-explanation">Article tone describes language in the cited coverage; it does not predict price movement. Links and publication times are supplied as research evidence.</p>}
      </div>

      <div className="panel ml-evidence-panel">
        <div className="eyebrow">CONTEXT</div><h3>News themes and ETF holdings</h3>
        {document.supporting_themes?.length ? <div className="news-themes">
          <b>Supporting news themes</b>
          <ul>{document.supporting_themes.map(theme => <li key={theme.theme}><span>{theme.label}</span><small>{theme.article_count} cited {theme.article_count === 1 ? 'article' : 'articles'} · matched: {theme.matched_terms.join(', ')}</small></li>)}</ul>
          <p className="news-explanation">Themes use versioned headline and article-text keyword rules. They are evidence labels, not model-generated topics.</p>
        </div> : <p className="news-explanation">{document.theme_coverage_status === 'no_keyword_matches' ? 'No themes matched the current keyword rules in the cited articles.' : 'No supporting themes were returned for this update.'}</p>}
        {document.affected_holdings?.items.length ? <div className="affected-holdings">
          <b>Companies mentioned in ETF holdings</b>
          <ul>{document.affected_holdings.items.map(holding => <li key={holding.symbol}><span>{holding.symbol}</span><small>{holding.weight_percent.toFixed(2)}% of SEC-reported NAV</small></li>)}</ul>
        </div> : null}
        {document.affected_holdings?.status === 'partial_sec_nport_symbol_mapping' && <p className="news-explanation">Matches use the latest SEC N-PORT filing available before this session. Unresolved issuer rows mean this list may be incomplete{document.affected_holdings.available_from ? ` · filed ${document.affected_holdings.available_from}` : ''}.</p>}
        {document.affected_holdings?.status === 'no_pre_cutoff_sec_snapshot' && <p className="news-explanation">No SEC holdings snapshot was available before this session, so article mentions are not matched to ETF holdings.</p>}
        {document.affected_holdings?.status === 'stale_sec_snapshot' && <p className="news-explanation">The latest SEC holdings snapshot is too old for this session; article mentions are not matched to ETF holdings{document.affected_holdings.last_available_from ? ` · last filing ${document.affected_holdings.last_available_from}` : ''}.</p>}
        {document.affected_holdings?.status === 'membership_data_unavailable' && <p className="news-explanation">Historical SEC holdings data is unavailable; article mentions are not matched to ETF holdings.</p>}
      </div>
    </div>}
  </section>
}

function ETFDetail({ apiKey }: { apiKey: string }) {
  const symbol = window.location.pathname.split('/')[2]?.toUpperCase() ?? ''
  const definition = findEtf(symbol)
  const [range, setRange] = useState<ChartRange>('1D')
  const [style, setStyle] = useState<ChartStyle>('area')
  const [extendedHours, setExtendedHours] = useState(false)
  const [benchmark, setBenchmark] = useState(symbol === 'SPY' ? '' : 'SPY')
  const [activeIndicators, setActiveIndicators] = useState<Set<IndicatorKey>>(new Set(['sma20']))
  const quote = useFinnhubQuote(symbol, apiKey)
  const candles = useTwelveDataCandles(symbol, range, TWELVE_DATA_API_KEY)
  const profile = useFinnhubProfile(symbol, apiKey)
  const comparison = useTwelveDataCandles(benchmark, range, TWELVE_DATA_API_KEY)
  const batchInference = useMlRecommendation(currentMarketDate(), symbol, true)
  const signalModel = SECTOR_SIGNAL_MODELS[symbol]
  const batchStatus = batchInferenceStatus(batchInference)
  const rangeRequest = twelveDataRangeRequest(range)
  const displayedCandles = useMemo(() => visibleCandles(candles.data ?? [], range, extendedHours), [candles.data, range, extendedHours])
  const displayedComparison = useMemo(() => visibleCandles(comparison.data ?? [], range, extendedHours), [comparison.data, range, extendedHours])
  const indicators = useIndicators(displayedCandles)
  const statistics = useMemo(() => calculateStatistics(displayedCandles, rangeRequest.interval === '1day' ? 252 : rangeRequest.interval === '1week' ? 52 : rangeRequest.interval === '1month' ? 12 : 98_280), [displayedCandles, rangeRequest.interval])
  if (!definition) return <FinnhubErrorState error={new FinnhubError(`${symbol} is not in the configured ETF universe.`, 'NO_DATA')}/>

  const toggleIndicator = (key: IndicatorKey) => {
    setActiveIndicators(current => {
      const next = new Set(current)
      if (next.has(key)) next.delete(key)
      else {
        const definition = INDICATORS.find(item => item.key === key)
        const overlayCount = INDICATORS.filter(item => item.kind === 'overlay' && next.has(item.key)).length
        if (definition?.kind === 'overlay' && overlayCount >= 3) return current
        next.add(key)
      }
      return next
    })
  }

  return <>
    <Topbar eyebrow={`FUND OVERVIEW · ${marketStatus().toUpperCase()}`} title={`${symbol} · ${profile.data?.name ?? definition.name}`}>
      <Link to="/" className="outline-btn">← Dashboard</Link>
      <button className="outline-btn" disabled={!candles.data?.length} onClick={() => csvDownload(symbol, candles.data ?? [])}><Download size={14}/> Download prices</button>
      <button className="outline-btn" onClick={() => { quote.refresh(); candles.refresh(); profile.refresh(); comparison.refresh() }}><RefreshCw size={14}/> Refresh</button>
    </Topbar>

    <section className="panel finnhub-viewer">
      <div className="viewer-header">
        <div className="quote-identity">
          {profile.data?.logo && <img src={profile.data.logo} alt="" className="etf-logo"/>}
          <div><div className="eyebrow">{profile.data?.exchange ?? 'US ETF'} · {profile.data?.currency ?? 'USD'}</div><h2>{definition.name}</h2><div className="quote-line"><strong>{formatPrice(quote.data?.current ?? candles.data?.at(-1)?.close)}</strong>{quote.data && <span className={quote.data.change >= 0 ? 'positive' : 'negative'}>{quote.data.change >= 0 ? '+' : ''}{quote.data.change.toFixed(2)} ({formatPercent(quote.data.changePercent)})</span>}</div><small>{marketStatus()} · quote {formatTimestamp(quote.data?.timestamp)}</small></div>
        </div>
        <div className="viewer-header-actions">
          <div className={`batch-status status-${batchStatus.tone}`} title={`Research outlook: ${batchStatus.label}`} aria-live="polite"><Database size={13}/><span>Research outlook · {batchStatus.label}</span></div>
          <div className="range-tabs large" aria-label="Chart range">{RANGES.map(option => <button key={option} className={range === option ? 'active' : ''} aria-pressed={range === option} onClick={() => setRange(option)}>{option}</button>)}</div>
        </div>
      </div>

      <div className="quote-stat-grid">
        <Metric label="Open" value={formatPrice(quote.data?.open)}/>
        <Metric label="Previous close" value={formatPrice(quote.data?.previousClose)}/>
        <Metric label="Day high" value={formatPrice(quote.data?.high)}/>
        <Metric label="Day low" value={formatPrice(quote.data?.low)}/>
        <Metric label="Period return" value={formatPercent(statistics?.returnPercent)} tone={(statistics?.returnPercent ?? 0) >= 0 ? 'positive' : 'negative'}/>
        <Metric label="Largest decline" value={formatPercent(statistics?.maximumDrawdown)} tone="negative"/>
      </div>

      <div className="chart-toolbar">
        <div className="segmented-control"><button className={style === 'area' ? 'active' : ''} aria-pressed={style === 'area'} onClick={() => setStyle('area')}>Area</button><button className={style === 'candles' ? 'active' : ''} aria-pressed={style === 'candles'} onClick={() => setStyle('candles')}>Candles</button></div>
        <div className="indicator-controls">{INDICATORS.map(indicator => <button key={indicator.key} className={activeIndicators.has(indicator.key) ? 'active' : ''} aria-pressed={activeIndicators.has(indicator.key)} onClick={() => toggleIndicator(indicator.key)}>{indicator.label}</button>)}</div>
        {(range === '1D' || range === '5D' || range === '1M' || range === '3M') && <label className="extended-hours-control"><input type="checkbox" checked={extendedHours} onChange={event => setExtendedHours(event.target.checked)}/><span>Extended hours</span></label>}
        <label className="benchmark-control"><span>Compare</span><select value={benchmark} onChange={event => setBenchmark(event.target.value)}><option value="">None</option>{ETF_UNIVERSE.filter(etf => etf.symbol !== symbol).map(etf => <option value={etf.symbol} key={etf.symbol}>{etf.symbol}</option>)}</select></label>
      </div>

      {candles.loading && !candles.data ? <div className="chart-placeholder large"/> : candles.error && !candles.data ? <FinnhubErrorState error={candles.error} retry={candles.refresh} provider="Twelve Data"/> : !displayedCandles.length ? <div className="panel empty-state"><BarChart3 size={20}/><div><h2>No price history available</h2><p>There are no prices for {symbol} in this period. Try another date range.</p></div></div> : <FinnhubChart symbol={symbol} candles={displayedCandles} benchmarkSymbol={benchmark} benchmark={displayedComparison} style={style} indicators={indicators} activeIndicators={activeIndicators}/>}
      {candles.error && candles.data && <div className="inline-warning"><AlertTriangle size={14}/> Prices could not be updated. Showing the last available history.</div>}
    </section>

    <section className="research-grid">
      <div className="panel stats-panel"><div className="panel-head"><div><div className="eyebrow">SELECTED RANGE</div><h2>Risk and performance</h2></div></div><div className="research-metrics">
        <Metric label="Annualized volatility" value={formatPercent(statistics?.annualizedVolatility)}/>
        <Metric label="Periods with a gain" value={formatPercent(statistics?.positiveSessions)}/>
        <Metric label="Period high" value={formatPrice(statistics?.periodHigh)}/>
        <Metric label="Period low" value={formatPrice(statistics?.periodLow)}/>
        <Metric label="Average volume" value={formatNumber(statistics?.averageVolume)}/>
        <Metric label="Price observations" value={formatNumber(displayedCandles.length)}/>
      </div></div>
    </section>

    {definition?.category === 'sector' && signalModel && <MlSignalSection symbol={symbol} model={signalModel} document={batchInference.news.data ?? batchInference.insights.data ?? batchInference.prediction.data} prediction={batchInference.prediction.data?.prediction}/>}
  </>
}

function Metric({ label, value, tone = '' }: { label: string; value: string; tone?: string }) {
  return <div className="metric"><span>{label}</span><b className={tone}>{value}</b></div>
}

// Kept exportable for backwards-compatible embeds; the dashboard is the only
// navigation surface and owns recommendations in each ETF tile.
export function Recommendation() {
  const [symbol, setSymbol] = useState('XLK')
  const [showAllArticles, setShowAllArticles] = useState(false)
  const [date, setDate] = useState(currentMarketDate())
  const [latest, setLatest] = useState(true)
  const ml = useMlRecommendation(date, symbol, latest)
  const document = ml.news.data ?? ml.insights.data ?? ml.prediction.data
  const prediction = ml.prediction.data?.prediction
  const error = ml.prediction.error ?? ml.news.error ?? ml.insights.error
  const provisional = document?.run_kind === 'intraday'
  const affectedHoldings = document?.affected_holdings?.items ?? []

  return <>
    <Topbar eyebrow="EXPLORE THE OUTLOOK" title="Recommendations">
      <label className="date-control"><span>Fund</span><select value={symbol} onChange={event => setSymbol(event.target.value)}>{ETF_UNIVERSE.map(etf => <option key={etf.symbol} value={etf.symbol}>{etf.symbol} · {etf.name}</option>)}</select></label>
      <label className="date-control"><span>Show</span><select value={latest ? 'latest' : 'date'} onChange={event => { setLatest(event.target.value === 'latest'); setDate(currentMarketDate()) }}><option value="latest">Latest available</option><option value="date">Choose a date</option></select></label>
      {!latest && <label className="date-control"><span>Research date</span><input type="date" max={currentMarketDate()} value={date} onChange={event => setDate(event.target.value)}/></label>}
      <button className="outline-btn" disabled={ml.loading} onClick={ml.refresh}><RefreshCw size={14}/>{ml.loading ? 'Updating…' : 'Refresh'}</button>
    </Topbar>
    <div className="notice-banner live-source"><BookOpen size={20}/><div><b>Research estimates only</b><span>Model probabilities are estimates, not calibrated confidence scores. No trades are executed by this platform.</span></div></div>
    <div aria-live="polite" aria-atomic="true">
      {ml.loading ? <div className="panel empty-state"><RefreshCw size={20}/><p>Loading research for {symbol}…</p></div> : null}
    </div>
    {!ml.loading && (error && !document ? <MlErrorState error={error} retry={ml.refresh}/> : <>
      <div className="research-update">
        <span>Research date: <b>{document?.date ?? date}</b></span>
        {document?.generated_at && <span>Updated <time dateTime={document.generated_at}>{new Date(document.generated_at).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' })}</time></span>}
        <span>{provisional ? 'During-market update' : 'After-market update'}</span>
      </div>
      <section className="recommendation-layout" aria-label={`${symbol} research`}>
        <div className="panel insight-panel">
          <div className="panel-head"><div><div className="eyebrow">{symbol} · {findEtf(symbol)?.name}</div><h2>Next trading day outlook</h2></div>{prediction && <div className="signal-status-group"><span className={`ml-status ${document?.model_validated === true ? 'validated' : ''}`}>{document?.model_validated === true ? 'Validated model' : 'Experimental'}</span><span className={`signal-pill ${prediction.direction.toLowerCase()}`}>{prediction.direction}</span></div>}</div>
          {prediction ? <>
            <div className="insight-primary"><strong>{(prediction.probability_positive_return * 100).toFixed(1)}%</strong><span>model-estimated probability of a higher closing price</span></div>
            {document?.model_validated !== true && <p className="research-estimate-note">Experimental research output. This probability is not a validated or calibrated confidence score.</p>}
            <div className="confidence-track" aria-hidden="true"><i style={{ width: `${prediction.probability_positive_return * 100}%` }}/></div>
            <p className="outlook-explanation">{prediction.direction === 'Bullish' ? 'The forecast leans toward a price increase.' : prediction.direction === 'Bearish' ? 'The forecast leans toward a price decrease.' : 'The forecast does not favor a clear direction.'}</p>
          </> : <div className="empty-state"><BookOpen size={22}/><div><h2>Forecast not yet available</h2><p>{error ? formatMlError(error) : 'There is not enough information to offer an outlook for this date.'}</p><Link to={`/etfs/${symbol}`} className="outline-btn">Explore {symbol} prices <ChevronRight size={14}/></Link></div></div>}
        </div>
        <div className="panel news-panel">
          <div className="panel-head"><div><div className="eyebrow">IN THE NEWS</div><h2>Related articles</h2></div><span>{document?.articles.length ?? 0} articles</span></div>
          {document?.articles.length ? <div className="news-list">{document.articles.slice(0, showAllArticles ? undefined : 8).map(article => <article id={`article-${encodeURIComponent(article.article_id)}`} className="news-item" key={article.article_id}>
            <div>{article.url && /^https?:\/\//i.test(article.url) ? <a href={article.url} target="_blank" rel="noopener noreferrer"><b>{article.headline}</b><span className="sr-only"> (opens in a new tab)</span></a> : <b>{article.headline}</b>}
              <small>{article.source} · <time dateTime={article.published_at}>{new Date(article.published_at).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' })}</time></small>
              {!!article.entities?.length && <small>Companies mentioned: {article.entities.join(', ')}</small>}
              {!!article.themes?.length && <small className="article-theme-evidence">Theme evidence: {article.themes.map(theme => `${theme.label} (${theme.matched_terms.join(', ')})`).join(' · ')}</small>}
            </div>
            <span className={article.sentiment_score > 0.1 ? 'positive' : article.sentiment_score < -0.1 ? 'negative' : ''}>{article.sentiment_score > 0.1 ? 'Positive tone' : article.sentiment_score < -0.1 ? 'Negative tone' : 'Mixed tone'}</span>
          </article>)}</div> : <div className="empty-state"><BookOpen size={22}/><div><h2>No articles available</h2><p>No news articles are available in this update. Check back later for more coverage.</p></div></div>}
          {(document?.articles.length ?? 0) > 8 && <button className="outline-btn" aria-expanded={showAllArticles} onClick={() => setShowAllArticles(value => !value)}>{showAllArticles ? 'Show fewer articles' : `Show all ${document?.articles.length} articles`}</button>}
          {!!document?.articles.length && <p className="news-explanation">Article tone describes the language in the news; it does not predict price movement.</p>}
          {!!document?.supporting_themes?.length && <div className="news-themes"><b>News themes</b><ul>{document.supporting_themes.map(theme => <li key={theme.theme}><span>{theme.label}</span><small>{theme.article_count} cited {theme.article_count === 1 ? 'article' : 'articles'} · matched: {theme.matched_terms.join(', ')}</small></li>)}</ul><p className="news-explanation">Themes use the versioned headline and article-text keyword rules shown with each citation; they are evidence labels, not model-generated topics.</p></div>}
          {document?.theme_coverage_status === 'no_keyword_matches' && <p className="news-explanation">No themes matched the current keyword rules in the cited articles.</p>}
          {affectedHoldings.length > 0 && <div className="affected-holdings"><b>Matched ETF holdings</b><ul>{affectedHoldings.map(holding => <li key={holding.symbol}><span>{holding.symbol}</span><small>{holding.weight_percent.toFixed(2)}% of SEC-reported NAV</small></li>)}</ul></div>}
          {document?.affected_holdings?.status === 'partial_sec_nport_symbol_mapping' && <p className="news-explanation">Matches use the latest SEC N-PORT filing available before this session. Unresolved issuer rows mean this list may be incomplete{document.affected_holdings.available_from ? ` · filed ${document.affected_holdings.available_from}` : ''}.</p>}
          {document?.affected_holdings?.status === 'no_pre_cutoff_sec_snapshot' && <p className="news-explanation">No SEC holdings snapshot was available before this session, so article mentions are not matched to ETF holdings.</p>}
          {document?.affected_holdings?.status === 'stale_sec_snapshot' && <p className="news-explanation">The latest SEC holdings snapshot is too old for this session; article mentions are not matched to ETF holdings{document.affected_holdings.last_available_from ? ` · last filing ${document.affected_holdings.last_available_from}` : ''}.</p>}
          {document?.affected_holdings?.status === 'membership_data_unavailable' && <p className="news-explanation">Historical SEC holdings data is unavailable; article mentions are not matched to ETF holdings.</p>}
        </div>
      </section>
    </>)}
  </>
}

function formatMlError(error: MlApiError) {
  switch (error.code) {
    case 'NO_VALIDATED_MODEL': return 'A forecast is not available for this fund yet. You can still explore its prices and available news.'
    case 'FEATURES_UNAVAILABLE': return 'No research is available for this date. Choose another trading day or select “Latest available.”'
    case 'INVALID_DATE': return 'Choose a valid research date using the date selector.'
    case 'NETWORK_ERROR': return 'We could not load the latest research. Check your connection and try again.'
    default: return 'Research is temporarily unavailable. Please try again shortly.'
  }
}

function MlErrorState({ error, retry }: { error: MlApiError; retry?: () => void }) {
  const title = error.code === 'FEATURES_UNAVAILABLE' ? 'No research for this date' : error.code === 'INVALID_DATE' ? 'Choose a research date' : 'Research is temporarily unavailable'
  return <div role="status" className="panel empty-state finnhub-error"><WifiOff size={22}/><div><h2>{title}</h2><p>{formatMlError(error)}</p>{retry && <button className="outline-btn" onClick={retry}><RefreshCw size={14}/> Try again</button>}</div></div>
}

function RouterView({ apiKey }: { apiKey: string }) {
  const path = window.location.pathname
  if (path.startsWith('/etfs/')) return <ETFDetail apiKey={apiKey}/>
  return <Dashboard apiKey={apiKey}/>
}

export default function App() {
  const apiKey = configuredFinnhubKey()
  return <Shell>
    <RouterView apiKey={apiKey}/>
  </Shell>
}
