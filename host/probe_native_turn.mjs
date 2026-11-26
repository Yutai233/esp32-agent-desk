// Installed DSH's agent loop and native tool executor, using a deterministic
// in-memory provider. No Desktop profile, API credentials or network model.
import assert from 'node:assert/strict'
import { createRequire } from 'node:module'
import { join } from 'node:path'
import { pathToFileURL } from 'node:url'
import { setTimeout as delay } from 'node:timers/promises'
import * as relay from './dsh-relay/index.js'

const install = process.env.DSH_INSTALL_DIR
assert.ok(install, 'Set DSH_INSTALL_DIR to the installed @deepseek-ai/dsh package')
const require = createRequire(join(install, 'package.json'))
assert.equal(require('./package.json').version, '0.2.2-rc.5')
const load = name => import(pathToFileURL(require.resolve('@deepseek-ai/' + name)))
const [cordis, session, projections, llm, prompt, tools, native, agents, loop] = await Promise.all([
  'cordis', 'dsh-session', 'dsh-session-projection', 'dsh-llm', 'dsh-system-prompt', 'dsh-tools',
  'dsh-tool-executor-native', 'dsh-agent', 'dsh-agent-loop',
].map(load))
const ctx = new cordis.Context()
for (const mod of [session, projections, llm, prompt, tools, native, agents, loop]) {
  await ctx.plugin(mod.default ?? mod, {})
}
let calls = 0, toolsRun = 0
class FixtureProvider extends llm.LlmAdapter {
  async *stream() {
    const first = ++calls === 1
    // Leave time for the bridge's one-second short-tool display window to expire.
    await delay(first ? 700 : 1400)
    if (first) {
      yield { type: 'tool-call-delta', index: 0, id: 'fixture-call', name: 'test', argumentsDelta: '{}' }
    } else {
      yield { type: 'text-delta', index: 0, text: 'OK' }
    }
    yield { type: 'finish', reason: { kind: 'completed' } }
  }
}
ctx.llm.registerAdapter(['buddy-fixture'], new FixtureProvider())
ctx.tools.register({
  name: 'test', description: 'In-memory test fixture',
  parameters: { type: 'object', properties: {}, additionalProperties: false },
  output: { schema: { type: 'string' }, render: (_args, result) => result },
  async execute() { ++toolsRun; await delay(20); return 'fixture passed' },
})
const agent = await ctx.agentLoop.create('buddy-native-fixture', { provider: 'buddy-fixture', model: 'fixture' })
// Production-shaped metrics from in-memory fixtures only. Exercise Cordis
// injection and HTTP transport without loading account credentials or history.
for (const [name, service] of Object.entries({
  sessionQuery: {
    listSessions: async () => [{ header: { id: 'metrics-fixture' }, live: true }],
    readSession: async () => ({
      inheritedEventCount: 0,
      events: [{ type: 'assistant/message', time: Date.now(), data: {
        turn: 1, step: 1, usage: { inputTokens: 123, outputTokens: 8, cacheReadTokens: 7 },
      } }],
    }),
  },
  sessionPersistence: { list: async () => [] },
  deepseekAccount: {
    getState: async () => ({ status: 'credential-stored' }),
    getBalance: async () => ({ status: 'ready', value: [{ currency: 'CNY', balance: '12.03' }] }),
  },
})) {
  ctx.provide(name)
  ctx.set(name, service)
}
await ctx.plugin(relay, { port: Number(process.argv[2]), metrics: true })
const status = Promise.withResolvers()
const events = []
const relevant = ['turn/start', 'tool/call', 'tool/result', 'turn/end']
ctx.on('session/event', (session, event) => {
  if (session.id !== agent.session.id || !relevant.includes(event.type)) return
  events.push(event.type)
  console.log('DSH', event.type)
  if (event.type === 'turn/end') status.resolve(event.data.reason.kind)
}, { global: true })
agent.followup(llm.createUserMessage({ content: [{ type: 'text', text: 'Run the fixture' }], source: { kind: 'user' } }))
const abort = new AbortController()
try {
  const reason = await Promise.race([status.promise, delay(8000, 'timeout', { signal: abort.signal })])
  assert.equal(reason, 'completed')
  assert.equal(toolsRun, 1)
  assert.deepEqual(events, relevant)
  await delay(250)
  console.log('PASS: installed DSH executed a native tool turn')
} finally {
  abort.abort()
}
