import { dayWindow, makeTodayReader, readAccountBalance } from './usage.js'

// Independent of lifecycle events. A slow account or history query cannot hold up
// the 3 s readiness heartbeat or emit stale results after the plugin unloads.
export function startMetrics(ctx, relay, send, enabled) {
  let tokenSample = null, balance = null
  let balanceHistory = []
  let tokenAt = 0, balanceAt = 0
  const sendStatus = () => {
    const now = Date.now()
    const { day } = dayWindow(now)
    const token = tokenSample?.day === day && now - tokenAt < 75_000 ? tokenSample : null
    const wallet = balance && now - balanceAt < 180_000 ? balance : null
    send({ event: 'host_status', relay, day, tokens: token?.tokens ?? null, minor: wallet?.minor ?? null, currency: wallet?.currency ?? null,
      ...(token?.history ? { token_history: token.history } : {}),
      ...(wallet && balanceHistory.length >= 2 ? { balance_history: balanceHistory } : {}),
    })
  }
  ctx.effect(() => {
    const timer = setInterval(sendStatus, 3000)
    timer.unref()
    sendStatus()
    return () => clearInterval(timer)
  }, 'publish ESP32 Agent Desk readiness')
  if (!enabled) return

  function poll(scope, period, read, store) {
    scope.effect(() => {
      const stop = new AbortController()
      let pending = false
      const refresh = async () => {
        if (pending || stop.signal.aborted) return
        pending = true
        try {
          const value = await read(stop.signal)
          if (!stop.signal.aborted) store(value)
        } catch {
          if (!stop.signal.aborted) store(null)
        } finally {
          pending = false
        }
      }
      const timer = setInterval(() => { void refresh() }, period)
      timer.unref()
      void refresh()
      return () => {
        stop.abort()
        clearInterval(timer)
        store(null)
      }
    }, 'sample ESP32 Agent Desk metrics')
  }

  ctx.inject(['sessionQuery', 'sessionPersistence'], scope => {
    const readToday = makeTodayReader()
    poll(scope, 20_000, signal => readToday(scope.sessionQuery, scope.sessionPersistence, signal), value => {
      tokenSample = value
      tokenAt = Date.now()
      sendStatus()
    })
  })
  ctx.inject(['deepseekAccount'], scope => {
    poll(scope, 60_000, () => readAccountBalance(scope.deepseekAccount), value => {
      if (!value || balance?.currency !== value.currency || Date.now() - balanceAt >= 180_000) balanceHistory = []
      if (value) {
        balanceHistory.push(value.minor)
        if (balanceHistory.length > 16) balanceHistory.shift()
      }
      balance = value
      balanceAt = Date.now()
      sendStatus()
    })
  })
}
