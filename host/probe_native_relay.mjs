import assert from 'node:assert/strict'
import { once } from 'node:events'
import { createServer } from 'node:http'
import { createRequire } from 'node:module'
import { join } from 'node:path'
import { pathToFileURL } from 'node:url'
import { setTimeout as delay } from 'node:timers/promises'
import * as relay from './dsh-relay/index.js'

// Desktop Electron's Node mode reads modules inside app.asar without unpacking.
// These are real in-memory DSH services, not a live profile, UI, or provider.
const install = process.argv[2] ?? process.env.DSH_INSTALL_DIR
if (!install) throw new Error('Pass the installed @deepseek-ai/dsh package path')
const resolve = createRequire(join(install, 'package.json')).resolve
const load = name => import(pathToFileURL(resolve(`@deepseek-ai/${name}`)))
const [cordis, sessions, projections, approval, questions] = await Promise.all(
  ['cordis', 'dsh-session', 'dsh-session-projection', 'dsh-user-approval', 'dsh-user-questions'].map(load),
)
assert.equal(createRequire(join(install, 'package.json'))('./package.json').version, '0.2.2-rc.5')

const received = []
const secret = 'never-forward-this-placeholder'
const server = createServer((req, res) => {
  let data = ''
  req.setEncoding('utf8')
  req.on('data', chunk => { data += chunk })
  req.on('end', () => {
    received.push({ path: req.url, data })
    res.writeHead(204).end()
  })
})
server.listen(0, '127.0.0.1')
await once(server, 'listening')

async function events(count) {
  for (let i = 0; i < 100 && received.length < count; i++) await delay(20)
  assert.equal(received.length, count)
  return received.map(({ path, data }) => {
    assert.equal(path, '/event')
    assert.ok(!data.includes(secret))
    return JSON.parse(data)
  })
}

try {
  const ctx = new cordis.Context()
  await ctx.plugin(sessions.default)
  await ctx.plugin(projections.default)
  await ctx.plugin(approval.default, { policy: 'ask' })
  await ctx.plugin(questions.default)
  const agents = new Map()
  ctx.provide('agents')
  ctx.set('agents', agents)
  const { promise: answer, resolve: finish } = Promise.withResolvers()
  ctx.on('approval/request', () => answer, { global: true })
  const questionAnswer = { answers: [{ id: secret, selected: [], custom: secret }] }
  const { promise: reply, resolve: respond } = Promise.withResolvers()
  ctx.on('user-questions/request', request => request.wait
    ? Promise.reject(new questions.UserQuestionError('Synthetic timeout', 'ASK_TIMED_OUT'))
    : reply, { global: true })
  await ctx.plugin(relay, { port: server.address().port, heartbeat: false })
  const session = ctx.sessions.create(secret)
  const agent = { id: secret, session }
  agents.set(agent.id, agent)
  session.append('turn/start', { turn: 1 })
  session.append('step/start', { turn: 1, step: 1 })
  session.append('tool/call', { turn: 1, step: 1, callId: secret, name: 'pwsh', arguments: secret })
  session.append('tool/result', {
    turn: 1, step: 1,
    message: { role: 'tool', toolCallId: secret, content: [], isError: true },
    error: { name: secret, code: secret, reason: secret }, meta: { secret },
  }, { surfaceOp: 'append' })
  await events(3)
  const asking = ctx.approval.request({ agent, toolName: secret, reason: secret })
  await events(4)
  finish('allowed-once')
  assert.equal(await asking, 'allowed-once')
  await events(5)
  const questioning = ctx.userQuestions.ask({ agent, questions: [{ id: secret, question: secret }] })
  await events(6)
  respond(questionAnswer)
  assert.deepEqual(await questioning, questionAnswer)
  await events(7)
  session.append('compaction/start', { turn: 1, compactionId: secret })
  session.append('compaction/end', { turn: 1, compactionId: secret, error: secret })
  session.append('turn/end', { turn: 1, reason: { kind: 'completed' } })
  session.append('turn/start', { turn: 2 })
  session.append('turn/end', { turn: 2, reason: { kind: 'error', error: { message: secret, code: secret } } })
  const results = await events(12)
  assert.deepEqual(results.map(event => event.event), [
    'turn_start', 'tool_start', 'tool_end', 'wait_start', 'wait_end', 'wait_start', 'wait_end',
    'compact_start', 'compact_end', 'turn_end', 'turn_start', 'turn_end',
  ])
  assert.deepEqual(results.map(event => event.seq), Array.from({ length: 12 }, (_, i) => i + 1))
  const sessionAlias = results[0].session_id
  assert.match(sessionAlias, /^[0-9a-f]{32}$/)
  assert.ok(results.every(event => event.session_id === sessionAlias && event.v === 1))
  assert.equal(results[1].tool, 'command')
  assert.equal(results[3].kind, 'approval')
  assert.equal(results[5].kind, 'question')
  for (const i of [1, 3, 5, 7]) {
    assert.match(results[i].id, /^[0-9a-f]{32}$/)
    assert.equal(results[i].id, results[i + 1].id)
  }
  assert.equal(results[9].outcome, 'completed')
  assert.equal(results[11].outcome, 'error')
  session.append('turn/start', { turn: 3 })
  session.append('step/start', { turn: 3, step: 1 })
  const timedQuestions = [{ id: secret, question: secret }]
  session.append('request/header', {
    reason: 'initial',
    header: { config: {}, tools: [{ name: 'ask_user_question', parameters: { properties: { timeout: {} } } }] },
  })
  session.append('tool/call', {
    turn: 3, step: 1, callId: secret, name: 'ask_user_question', arguments: JSON.stringify({ questions: timedQuestions }),
  })
  const pending = await ctx.userQuestions.askTimed({ agent, questions: timedQuestions }, secret, 1000)
  assert.deepEqual(pending, { pending: true, callId: secret })
  session.append('tool/result', {
    turn: 3, step: 1,
    message: { role: 'tool', toolCallId: secret, content: [{ type: 'text', text: JSON.stringify(pending) }] },
  }, { surfaceOp: 'append' })
  session.append('turn/end', { turn: 3, reason: { kind: 'completed' } })
  const waiting = (await events(19)).slice(12)
  assert.deepEqual(waiting.map(event => event.event), [
    'turn_start', 'tool_start', 'wait_start', 'wait_end', 'wait_start', 'tool_end', 'turn_end',
  ])
  session.append('user/message', {
    role: 'user', id: secret, content: [{ type: 'text', text: JSON.stringify(questionAnswer) }],
    source: { kind: 'user-question-reply', callId: secret, outcome: 'answered' },
  }, { surfaceOp: 'append' })
  const settled = (await events(20)).at(-1)
  assert.equal(settled.event, 'wait_end')
  assert.equal(waiting[2].id, waiting[4].id)
  assert.equal(waiting[4].id, settled.id)
  console.log('Native DSH 0.2.2-rc.5 relay: 20 sanitized events, including timed question continuation and late reply')
} finally {
  await new Promise((resolve, reject) => server.close(error => error ? reject(error) : resolve()))
}
