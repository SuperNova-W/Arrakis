import { useEffect, useState } from 'react'
import { liveMarketClient } from './client'
import type { ConnectionStatus, LiveBar, LiveTrade } from './types'

type LiveMarketState = {
  symbol: string
  status: ConnectionStatus
  lastTradeFresh: boolean
  lastTrade: LiveTrade | null
  oneMinuteBar: LiveBar | null
  fiveMinuteBar: LiveBar | null
}

export type LiveMarketResult = Omit<LiveMarketState, 'symbol'>

function initialState(symbol: string): LiveMarketState {
  return {
    symbol,
    status: liveMarketClient.getStatus(),
    lastTradeFresh: false,
    lastTrade: null,
    oneMinuteBar: null,
    fiveMinuteBar: null,
  }
}

export function useLiveMarket(symbol: string): LiveMarketResult {
  const [state, setState] = useState<LiveMarketState>(() => initialState(symbol))

  useEffect(() => {
    if (!symbol) return

    let staleTimer: number | null = null
    const unsubscribe = liveMarketClient.subscribe((message, status) => {
      const isSymbolUpdate = message?.type === 'market_update' && message.trade.symbol === symbol
      let freshForThisUpdate = false
      if (isSymbolUpdate) {
        if (staleTimer !== null) window.clearTimeout(staleTimer)
        const ageMs = Date.now() - Date.parse(message.trade.timestamp)
        freshForThisUpdate = ageMs >= 0 && ageMs <= 120_000
        if (freshForThisUpdate) {
          const eventId = message.trade.event_id
          staleTimer = window.setTimeout(() => {
            setState(current => current.symbol === symbol && current.lastTrade?.event_id === eventId
              ? { ...current, lastTradeFresh: false }
              : current)
          }, 120_000 - ageMs)
        }
      }
      setState(current => {
        const next = current.symbol === symbol ? current : initialState(symbol)
        if (!message) return { ...next, status, lastTradeFresh: status === 'live' && next.lastTradeFresh }
        if (!isSymbolUpdate || message.type !== 'market_update') {
          return { ...next, status }
        }
        return {
          symbol,
          status,
          lastTradeFresh: freshForThisUpdate,
          lastTrade: message.trade,
          oneMinuteBar: message.one_minute,
          fiveMinuteBar: message.five_minute,
        }
      })
    })
    return () => {
      unsubscribe()
      if (staleTimer !== null) window.clearTimeout(staleTimer)
    }
  }, [symbol])

  const current = state.symbol === symbol ? state : initialState(symbol)
  return {
    status: current.status,
    lastTradeFresh: current.lastTradeFresh,
    lastTrade: current.lastTrade,
    oneMinuteBar: current.oneMinuteBar,
    fiveMinuteBar: current.fiveMinuteBar,
  }
}
