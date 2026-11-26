import { test } from 'node:test'
import assert from 'node:assert/strict'
import { dayWindow, makeTodayReader, readAccountBalance, recentDays, sumOwnedDay, sumOwnedDays, walletAmount } from './dsh-relay/usage.js'

const win = dayWindow(new Date(2026, 10, 23, 12).getTime())
const usage = (input, output = 0) => ({ inputTokens: input, outputTokens: output })
const message = (step, report, time = win.start) => ({ type: 'assistant/message', time, data: { turn: 1, step, usage: report } })

test('local day, four buckets, and fork-owned samples only', () => {
  assert.equal(win.day, 20261123)
  assert.equal(new Date(win.start).getHours(), 0)
  assert.equal(new Date(win.end).getDate(), 24)
  const total = sumOwnedDay([
    message(1, usage(100)),
    message(1, usage(200), win.start - 1),
    message(2, { ...usage(4, 3), cacheReadTokens: 20, cacheWriteTokens: 2, reasoningTokens: 9 }),
    message(3, usage(999), win.end),
  ], 1, win)
  assert.equal(total, 29)
})

test('stream fallback, duplicate final sample replacement, and retry', () => {
  const attempt = { type: 'assistant/attempt', time: win.start, data: { turn: 1, step: 1, stream: [
    { type: 'usage', usage: usage(5) }, { type: 'usage', usage: usage(10) },
  ] } }
  const retry = { type: 'llm/retry-started', data: { turn: 1, step: 1 } }
  assert.equal(sumOwnedDay([attempt, message(1, usage(12))], 0, win), 12)
  assert.equal(sumOwnedDay([attempt, retry, message(1, usage(12))], 0, win), 22)
  assert.equal(sumOwnedDay([attempt, message(1, usage(12), win.end)], 0, win), 0)
  assert.equal(sumOwnedDay([message(1, usage(-1))], 0, win), null)
  assert.equal(sumOwnedDay([message(1, usage(1), 'invalid')], 0, win), null)
})

test('seven chronological days, with replacement across midnight', () => {
  const days = recentDays(win.start)
  assert.deepEqual(days.map(x => x.day), [20261117, 20261118, 20261119, 20261120, 20261121, 20261122, 20261123])
  assert.ok(days.slice(1).every((d, i) => days[i].end === d.start))
  assert.deepEqual(sumOwnedDays([
    message(1, usage(8), days[0].start),
    message(2, usage(11), days[6].start - 1),
    message(2, usage(14), days[6].start),
  ], 0, days), [8, 0, 0, 0, 0, 0, 14])
})

test('profile reader caches persisted revisions, refreshes live samples, and resets at midnight', async () => {
  const readToday = makeTodayReader(), signal = new AbortController().signal
  let revision = 8, reads = { a: 0, b: 0 }
  const listSessions = async () => [{ header: { id: 'a' }, live: false }, { header: { id: 'b' }, live: true }]
  const readSession = async id => ({ events: [message(1, usage(++reads[id]))], inheritedEventCount: 0 })
  const persistence = { list: async () => [{ header: { id: 'a' }, revision }] }
  assert.deepEqual(await readToday({ listSessions, readSession }, persistence, signal, win.start), {
    day: win.day, tokens: 2, history: [0, 0, 0, 0, 0, 0, 2],
  })
  assert.equal((await readToday({ listSessions, readSession }, persistence, signal, win.start)).tokens, 3)
  assert.deepEqual(reads, { a: 1, b: 2 })
  ++revision
  assert.equal((await readToday({ listSessions, readSession }, persistence, signal, win.start)).tokens, 5)
  assert.equal((await readToday({ listSessions, readSession }, persistence, signal, win.end)).tokens, 0)
  assert.deepEqual(reads, { a: 3, b: 4 })
  assert.equal((await readToday(null, null, signal, win.end)).tokens, null)
})

test('native balance is exact per currency; signed-out and malformed values stay unavailable', async () => {
  const wallet = (currency, balance) => ({ currency, balance })
  const ready = (value, bonusWallets = []) => ({ status: 'ready', value, bonusWallets })
  const result = ready([wallet('CNY', '1.004'), wallet('USD', '9000.99')], [wallet('CNY', '1e-3')])
  assert.deepEqual(walletAmount(result), { minor: 101, currency: 1 })
  assert.deepEqual(walletAmount(ready([wallet('USD', '-1.005')])), { minor: -101, currency: 2 })
  assert.deepEqual(walletAmount(ready([wallet('USD', '0')])), { minor: 0, currency: 2 })
  assert.equal(walletAmount(ready([wallet('USD', 'e2')])), null)
  assert.equal(walletAmount(ready([wallet('USD', '999999999999.99')])), null)
  assert.equal(await readAccountBalance({ getState: async () => ({ status: 'signed-out' }), getBalance: assert.fail }), null)
  assert.deepEqual(await readAccountBalance({ getState: async () => ({ status: 'credential-stored' }), getBalance: async () => result }), { minor: 101, currency: 1 })
})
