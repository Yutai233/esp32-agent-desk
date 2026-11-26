import { setImmediate as yieldToHost } from 'node:timers/promises'

const MAX_SESSIONS = 2048
export const MAX_BALANCE_MINOR = 99_999_999_999

export function dayWindow(now = Date.now()) {
  const date = new Date(now)
  date.setHours(0, 0, 0, 0)
  const start = date.getTime()
  const day = date.getFullYear() * 10_000 + (date.getMonth() + 1) * 100 + date.getDate()
  date.setDate(date.getDate() + 1)
  return { start, end: date.getTime(), day }
}

function sample(event) {
  const data = event.data
  let usage = event.type === 'assistant/message' ? data.usage : undefined
  if (usage == null && Array.isArray(data.stream)) {
    usage = data.stream.findLast(part => part?.type === 'usage')?.usage
  }
  if (usage == null) return undefined
  const parts = [usage.inputTokens, usage.outputTokens, usage.cacheReadTokens ?? 0, usage.cacheWriteTokens ?? 0]
  if (!parts.every(value => Number.isSafeInteger(value) && value >= 0)) return null
  const sum = parts.reduce((a, b) => a + b, 0)
  return Number.isSafeInteger(sum) ? sum : null
}

// Match the installed tokenUsage projection's per-attempt replacement rule,
// but assign each finalized sample to the local day of its durable event.
// Fork-inherited events have already been billed in their original Session.
export const TOKEN_DAYS = 7

export function recentDays(now = Date.now()) {
  const today = new Date(now)
  return Array.from({ length: TOKEN_DAYS }, (_, index) => {
    const day = new Date(today)
    day.setDate(today.getDate() - (TOKEN_DAYS - 1 - index))
    return dayWindow(day.getTime())
  })
}

export function sumOwnedDay(events, inherited, window) {
  return sumOwnedDays(events, inherited, [window])?.[0] ?? null
}

export function sumOwnedDays(events, inherited, windows) {
  const count = new Array(windows.length).fill(0)
  let last
  if (!Number.isSafeInteger(inherited) || inherited < 0 || inherited > events.length) return null
  for (let i = inherited; i < events.length; ++i) {
    const event = events[i]
    if (event.type !== 'assistant/attempt' && event.type !== 'assistant/message' && event.type !== 'llm/retry-started') continue
    const { turn, step } = event.data
    if (event.type === 'llm/retry-started') {
      if (last?.turn === turn && last.step === step) last = undefined
      continue
    }
    const amount = sample(event)
    if (amount === undefined) continue // Providers with no recorded usage contribute no sample.
    if (!Number.isSafeInteger(event.time)) return null
    const slot = windows.findIndex(({ start, end }) => event.time >= start && event.time < end)
    if (amount === null && slot !== -1) return null
    if (last?.turn === turn && last.step === step && last.slot !== -1) count[last.slot] -= last.amount
    if (slot !== -1) {
      count[slot] += amount
      if (!Number.isSafeInteger(count[slot])) return null
    }
    last = { turn, step, slot, amount }
  }
  return count
}

export function makeTodayReader() {
  let cacheDay, cache = new Map()
  return async (query, persistence, signal, now = Date.now()) => {
    const windows = recentDays(now)
    const day = windows.at(-1).day
    if (day !== cacheDay) {
      cacheDay = day
      cache.clear()
    }
    const unavailable = { day, tokens: null, history: null }
    if (!query?.listSessions || !query?.readSession) return unavailable
    const records = await query.listSessions()
    if (records.length > MAX_SESSIONS) return unavailable // Never label a truncated sum as complete.
    const revisions = new Map((await persistence?.list({ signal }) ?? []).map(row => [row.header.id, row.revision]))
    const nextCache = new Map()
    const totals = new Array(TOKEN_DAYS).fill(0)
    for (const { header, live } of records) {
      signal.throwIfAborted()
      const revision = live ? undefined : revisions.get(header.id)
      const saved = revision === undefined ? undefined : cache.get(header.id)
      let counts
      if (saved && saved.revision === revision) {
        counts = saved.counts
      } else {
        const snap = await query.readSession(header.id)
        counts = sumOwnedDays(snap.events, snap.inheritedEventCount, windows)
        await yieldToHost(undefined, { signal })
      }
      if (!counts) return unavailable
      for (let i = 0; i < TOKEN_DAYS; ++i) {
        totals[i] += counts[i]
        if (!Number.isSafeInteger(totals[i])) return unavailable
      }
      if (revision !== undefined) nextCache.set(header.id, { revision, counts })
    }
    cache = nextCache
    return { day, tokens: totals.at(-1), history: totals }
  }
}

export function walletAmount(result) {
  if (result?.status !== 'ready') return null
  const all = [...(result.value ?? []), ...(result.bonusWallets ?? [])]
  if (!all.length) return null
  // Account balances are decimal strings. Sum each currency exactly before
  // reducing to cents (ties away from zero), including tiny bonus balances.
  const unitScale = 24
  const unit = 10n ** BigInt(unitScale - 2)
  const amounts = new Map()
  for (const wallet of all) {
    if (!['CNY', 'USD'].includes(wallet?.currency) || typeof wallet.balance !== 'string' || wallet.balance.length > 64) return null
    const match = /^([+-]?)(\d*)(?:\.(\d*))?(?:e([+-]?\d+))?$/i.exec(wallet.balance)
    if (!match) return null
    const [, sign, whole, fraction = '', exp = '0'] = match
    if (!whole && !fraction) return null
    const offset = unitScale + Number(exp) - fraction.length
    if (offset < 0 || offset > 50) return null
    const amount = BigInt((whole + fraction) || '0') * 10n ** BigInt(offset) * (sign === '-' ? -1n : 1n)
    amounts.set(wallet.currency, (amounts.get(wallet.currency) ?? 0n) + amount)
  }
  // Prefer CNY when both have funds; never add unlike currencies.
  const name = amounts.get('CNY') ? 'CNY' : amounts.get('USD') ? 'USD' : amounts.has('CNY') ? 'CNY' : 'USD'
  const amount = amounts.get(name)
  const rounded = Number(amount < 0n ? -((-amount + unit / 2n) / unit) : (amount + unit / 2n) / unit)
  if (!Number.isSafeInteger(rounded) || Math.abs(rounded) > MAX_BALANCE_MINOR) return null
  return { minor: rounded, currency: name === 'CNY' ? 1 : 2 }
}

export async function readAccountBalance(account) {
  if (!account?.getBalance || !account?.getState) return null
  if ((await account.getState())?.status !== 'credential-stored') return null
  return walletAmount(await account.getBalance({
    version: process.env.DSH_CLIENT_VERSION || process.env.DSH_VERSION || '0.2.2-rc.5',
    locale: process.env.DSH_LOCALE || 'zh-CN',
    timezoneOffsetSeconds: -new Date().getTimezoneOffset() * 60,
  }))
}
