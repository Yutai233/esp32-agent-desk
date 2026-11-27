import { createHmac, randomBytes } from 'node:crypto'
import { request } from 'node:http'
import { installBridgeApi } from './api.js'
import { createBridgeService } from './bridge.js'
import { startMetrics } from './metrics.js'

export const name = 'agent-buddy-dsh-relay'
export const inject = ['sessions']

const categories = new Map([
  ['run_tests', 'test'], ['test', 'test'],
  ['bash', 'command'], ['pwsh', 'command'], ['run_code', 'command'], ['terminal', 'command'],
  ['read', 'read'], ['read_image', 'read'],
  ['write', 'write'], ['edit', 'write'], ['str_replace_editor', 'write'],
  ['grep', 'search'], ['glob', 'search'], ['web_fetch', 'search'], ['web_search', 'search'],
  ['advanced_search', 'search'], ['multi_search', 'search'], ['research', 'search'],
  ['platform_search', 'search'], ['domain_search', 'search'],
])
const makeId = () => randomBytes(16).toString('hex')
const uint32 = value => Number.isInteger(value) && value >= 0 && value <= 0xffffffff
const root = session => session != null && session.header?.origin !== 'subagent'
const MAX_QUEUE = 256

export function apply(ctx, config = {}) {
  const port = config.port ?? 8765
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new RangeError('ESP32 Agent Desk relay port is invalid')
  const bearer = process.env.AGENT_BUDDY_RELAY_TOKEN
  if (bearer !== undefined && !/^[A-Za-z0-9_-]{16,128}$/.test(bearer)) {
    throw new Error('ESP32 Agent Desk relay token format is invalid')
  }
  const key = randomBytes(32)
  const entries = new WeakMap()
  const pending = []
  let active = null
  let stopped = false
  let scheduled = false

  function drain() {
    scheduled = false
    if (stopped || active || !pending.length) return
    const body = pending.shift()
    const req = request({
      hostname: '127.0.0.1', port, method: 'POST', path: '/event', agent: false,
      signal: AbortSignal.timeout(750),
      headers: {
        'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body),
        ...(bearer === undefined ? {} : { Authorization: `Bearer ${bearer}` }),
      },
    }, res => res.resume())
    active = req
    req.on('error', () => {}) // Bridge absent or rejected: DSH behaviour is unchanged.
    req.on('close', () => {
      active = null
      drain()
    })
    req.end(body)
  }

  function entry(session) {
    let item = entries.get(session)
    if (!item) {
      item = { id: makeId(), seq: 0, foreground: new Set(), continued: new Set() }
      entries.set(session, item)
    }
    return item
  }

  function opaque(session, kind, rawId) {
    if (typeof rawId !== 'string') return null
    return createHmac('sha256', key).update(JSON.stringify([entry(session).id, kind, rawId]))
      .digest('hex').slice(0, 32)
  }

  function send(fields) {
    if (stopped || pending.length >= MAX_QUEUE) return
    pending.push(JSON.stringify({ v: 1, ...fields }))
    if (!active && !scheduled) {
      scheduled = true
      queueMicrotask(drain)
    }
  }

  function emit(session, event, fields = {}) {
    if (stopped || !root(session) || pending.length >= MAX_QUEUE) return
    const item = entry(session)
    if (item.seq === 0xffffffff) return
    send({ event, session_id: item.id, seq: ++item.seq, ...fields })
  }

  if (config.heartbeat !== false) startMetrics(ctx, makeId(), send, config.metrics === true)

  ctx.on('session/event', (session, { type, data }) => {
    if (!root(session)) return
    switch (type) {
      case 'turn/start':
        if (uint32(data.turn)) emit(session, 'turn_start', { turn_id: data.turn })
        break
      case 'turn/end': {
        if (!uint32(data.turn)) break
        const reason = data.reason?.kind
        const outcome = reason === 'completed' || reason === 'error' ? reason : reason === 'aborted' ? 'cancelled' : 'other'
        emit(session, 'turn_end', { turn_id: data.turn, outcome })
        break
      }
      case 'tool/call':
      case 'tool/result': {
        if (!uint32(data.turn)) break
        const starting = type === 'tool/call'
        const id = opaque(session, 'tool', starting ? data.callId : data.message?.toolCallId)
        if (id !== null) {
          if (starting) emit(session, 'tool_start', { turn_id: data.turn, id, tool: categories.get(data.name) ?? 'other' })
          else emit(session, 'tool_end', { turn_id: data.turn, id })
        }
        break
      }
      case 'compaction/start':
      case 'compaction/end': {
        const id = opaque(session, 'compact', data.compactionId)
        if (id !== null) emit(session, type === 'compaction/start' ? 'compact_start' : 'compact_end', { id })
        break
      }
    }
  }, { global: true })

  ctx.on('session/disposed', session => {
    if (!entries.has(session)) return
    emit(session, 'session_end')
  }, { global: true })

  function observeWait(kind, request, next) {
    const session = request.agent?.session
    if (!root(session) || request.signal?.aborted) return next()
    const timedId = kind === 'question' ? opaque(session, 'question', request.wait?.callId) : null
    const id = timedId ?? makeId()
    const item = entry(session)
    item.foreground.add(id)
    emit(session, 'wait_start', { id, kind })
    const close = () => {
      if (item.foreground.delete(id) && !item.continued.has(id)) emit(session, 'wait_end', { id })
      request.signal?.removeEventListener('abort', close)
    }
    request.signal?.addEventListener('abort', close, { once: true })
    try {
      return Promise.resolve(next()).finally(close)
    } catch (error) {
      close()
      throw error
    }
  }

  // These are dedicated, real dispatches. Never use tool names/results to guess
  // waiting, and don't show policy 'never' approvals (no waterfall is dispatched).
  const observe = { global: true, prepend: true }
  ctx.on('approval/request', (req, next) => observeWait('approval', req, next), observe)
  ctx.on('user-questions/request', (req, next) => {
    const confirm = req.questions?.some(question => question.intent?.kind === 'approval'
      || question.intent?.kind === 'plan-review')
    return observeWait(confirm ? 'approval' : 'question', req, next)
  }, observe)

  // A timed question can remain answerable after its foreground request and turn
  // close. Use DSH's own projection and immediately discard every field but IDs.
  ctx.inject(['sessionProjections'], scope => scope.sessionProjections.onChanged((session, projection, view) => {
    if (projection !== 'userQuestions' || !root(session)) return
    const item = entry(session)
    const continued = new Set(view.active.filter(question => question.state === 'continued')
      .map(question => opaque(session, 'question', question.callId)).filter(Boolean))
    for (const id of continued) {
      if (!item.continued.has(id) && !item.foreground.has(id)) emit(session, 'wait_start', { id, kind: 'question' })
    }
    for (const id of item.continued) {
      if (!continued.has(id) && !item.foreground.has(id)) emit(session, 'wait_end', { id })
    }
    item.continued = continued
  }))

  // The settings page (client half) drives the bridge process through these
  // routes; the supervisor itself keeps running when no connection service
  // exists, so a headless host still gets the serial screen.
  const bridge = createBridgeService({ port })
  void bridge.startIfEnabled()
  ctx.inject(['connection'], scope => {
    installBridgeApi(scope, bridge)
  })
  ctx.effect(() => () => bridge.dispose(), 'close ESP32 Agent Desk bridge supervisor')

  ctx.effect(() => () => {
    stopped = true
    pending.length = 0
    active?.destroy()
  }, 'close ESP32 Agent Desk event relay')
}
