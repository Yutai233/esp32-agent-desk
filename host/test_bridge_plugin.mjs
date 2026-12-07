// Tests for the ESP32 Agent Desk bridge plugin (host half + browser half).
//
// Run with: node host/test_bridge_plugin.mjs
// These tests never touch a real DSH process: the host half is exercised against
// the real Python bridge, and the browser half is rendered with a stub React.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import path from 'node:path'
import { test } from 'node:test'
import vm from 'node:vm'
import { fileURLToPath } from 'node:url'

import { installBridgeApi } from './dsh-relay/api.js'
import { searchAirCities } from './dsh-relay/air-city.js'
import { airCityChoices, airSearchReducer, initialAirSearch } from './dsh-relay/client/air-city-state.js'
import {
  LISTEN_PORT,
  applyPatch,
  bridgeArgs,
  createBridgeService,
  defaultConfig,
  probePort,
  readConfig,
  writeConfig,
} from './dsh-relay/bridge.js'

const here = path.dirname(fileURLToPath(import.meta.url))
const projectDir = path.resolve(here, '..')
const python = process.env.ABB_PYTHON || 'python'
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms))

async function waitFor(check, timeoutMs = 10000, interval = 150) {
  const deadline = Date.now() + timeoutMs
  while (Date.now() < deadline) {
    if (await check()) return true
    await sleep(interval)
  }
  return false
}

test('bridgeArgs builds the python command line', () => {
  assert.deepEqual(
    bridgeArgs({ comPort: 'COM7', diagnostics: false }, 8765),
    ['-m', 'host.bridge', '--listen-port', '8765', '--stop-on-stdin-eof', '--port', 'COM7'],
  )
  assert.deepEqual(
    bridgeArgs({ comPort: '', diagnostics: true }, 9000),
    ['-m', 'host.bridge', '--listen-port', '9000', '--stop-on-stdin-eof', '--no-serial', '--diagnostics'],
  )
  assert.deepEqual(
    bridgeArgs({ transport: 'ble', bleAddress: '44:BD:8D:77:B4:DA', comPort: 'COM7' }, 9000),
    ['-m', 'host.bridge', '--listen-port', '9000', '--stop-on-stdin-eof', '--ble', '44:BD:8D:77:B4:DA', '--report-ble-status'],
  )
  assert.ok(bridgeArgs({ transport: 'none', comPort: 'COM7' }).includes('--no-serial'))
})

test('applyPatch accepts the settings page payload and rejects bad values', () => {
  const base = defaultConfig()
  assert.equal(applyPatch(base, { enabled: true }).enabled, true)
  assert.equal(applyPatch(base, { comPort: ' COM7 ' }).transport, 'usb')
  assert.equal(applyPatch(base, { transport: 'ble', bleAddress: ' 44:bd:8d:77:b4:da ' }).bleAddress, '44:BD:8D:77:B4:DA')
  assert.throws(() => applyPatch(base, { transport: 'ble', bleAddress: 'ESP32 Agent Desk' }), /蓝牙地址不合法/)
  assert.throws(() => applyPatch(base, { transport: 'wifi' }), /不支持的连接方式/)
  assert.throws(() => applyPatch(base, { enabled: true, transport: 'usb' }), /请选择 USB 串口/)
  assert.equal(applyPatch(base, { comPort: '' }).comPort, '')
  assert.equal(applyPatch(base, { python: '"C:\\Python314\\python.exe"' }).python, 'C:\\Python314\\python.exe')
  assert.equal(applyPatch(base, { diagnostics: true }).diagnostics, true)
  assert.equal(applyPatch(base, { unrelated: 1 }).enabled, false)
  assert.throws(() => applyPatch(base, { comPort: 'tty' }), /串口名不合法/)
  assert.equal(applyPatch(base, { comPort: ' COM7\n' }).comPort, 'COM7')
  assert.throws(() => applyPatch(base, { python: '   ' }), /Python 命令不能为空/)
  assert.throws(() => applyPatch(base, { enabled: 'yes' }), /开关值/)
  assert.throws(() => applyPatch(base, { projectDir: path.join(tmpdir(), 'abb-missing-dir-xyz') }), /项目目录不存在/)
})

test('Git card setting keeps a selected worktree as a single argument and can be cleared', () => {
  const base = defaultConfig()
  const watch = path.join(projectDir, 'repo with spaces')
  const next = applyPatch(base, { gitWatchDir: `"${watch}"` })
  assert.equal(base.gitWatchDir, '')
  assert.equal(next.gitWatchDir, watch)
  assert.deepEqual(bridgeArgs(next).slice(-2), ['--git-watch-dir', watch])
  assert.ok(!bridgeArgs(applyPatch(next, { gitWatchDir: ' ' })).includes('--git-watch-dir'))
  assert.throws(() => applyPatch(base, { gitWatchDir: '../repo' }), /绝对路径/)
  assert.throws(() => applyPatch(base, { gitWatchDir: null }), /不合法/)
})

const aqiCity = { id: 1234, name: '南京', admin: '江苏', country: '中国', lat: 32.0617, lon: 118.7778 }

function providerCity(id = aqiCity.id) {
  return { id, name: aqiCity.name, admin1: aqiCity.admin, country: aqiCity.country,
    latitude: aqiCity.lat, longitude: aqiCity.lon, timezone: 'Asia/Shanghai', population: 999 }
}

test('AQI setting is optional, validates an exact record, and supplies only coordinate flags', () => {
  const base = defaultConfig()
  assert.equal(base.airCity, null)
  const next = applyPatch(base, { airCity: aqiCity })
  assert.deepEqual(next.airCity, aqiCity)
  assert.notEqual(next.airCity, aqiCity)
  assert.deepEqual(applyPatch(next, { diagnostics: true }).airCity, aqiCity)
  assert.deepEqual(bridgeArgs(next), [...bridgeArgs(base), '--air-lat', '32.0617', '--air-lon', '118.7778'])
  assert.deepEqual(bridgeArgs(applyPatch(next, { airCity: null })), bridgeArgs(base))
  assert.deepEqual(bridgeArgs({ ...next, airCity: { ...aqiCity, lat: -0.000000002, lon: 0 } }).slice(-4),
    ['--air-lat', '-0.000000002', '--air-lon', '0'])
  for (const candidate of [undefined, '', [], {}, { ...aqiCity, id: 0 }, { ...aqiCity, id: 4.2 },
    { ...aqiCity, lat: '32.0617' }, { ...aqiCity, lat: 91 }, { ...aqiCity, lon: -181 },
    { ...aqiCity, lat: NaN }, { ...aqiCity, lon: Infinity }, { ...aqiCity, name: '   ' },
    { ...aqiCity, name: 'private\ntext' }, { ...aqiCity, country: null }, { ...aqiCity, private: 'raw-query' }]) {
    assert.throws(() => applyPatch(base, { airCity: candidate }), { message: 'Invalid AQI city selection.' })
  }
})

test('AQI settings persist only selected fields and tolerate invalid or old JSON', () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-aqi-'))
  try {
    const file = path.join(dir, 'config.json')
    writeConfig({ ...defaultConfig(), airCity: aqiCity, query: 'private', results: [aqiCity] }, file)
    const disk = JSON.parse(readFileSync(file, 'utf8'))
    assert.deepEqual(Object.keys(disk).sort(), Object.keys(defaultConfig()).sort())
    assert.deepEqual(disk.airCity, aqiCity)
    assert.deepEqual(readConfig(file).airCity, aqiCity)
    writeFileSync(file, JSON.stringify({ enabled: true, airCity: { ...aqiCity, extra: 'invalid' } }))
    assert.equal(readConfig(file).enabled, true)
    assert.equal(readConfig(file).airCity, null)
    writeFileSync(file, JSON.stringify({ enabled: true }))
    assert.equal(readConfig(file).airCity, null)
    writeConfig({ ...defaultConfig(), airCity: null }, file)
    assert.equal(JSON.parse(readFileSync(file, 'utf8')).airCity, null)
  } finally {
    rmSync(dir, { recursive: true, force: true })
  }
})

test('AQI lookup encodes user input at a fixed HTTPS endpoint, bounds results and strips metadata', async () => {
  const query = '南京 Nanjing &country=wrong/?#'
  let requested
  const result = await searchAirCities({ query, language: 'zh', url: 'http://wrong.test', count: 99 }, {
    fetchImpl: async (url, options) => {
      requested = { url, options }
      return Response.json({ results: [providerCity(), providerCity(), { ...providerCity(), id: 'bad' },
        ...Array.from({ length: 20 }, (_, index) => providerCity(index + 1))] })
    },
  })
  assert.equal(requested.url.origin + requested.url.pathname, 'https://geocoding-api.open-meteo.com/v1/search')
  assert.deepEqual([...requested.url.searchParams], [['name', query], ['count', '8'], ['language', 'zh'], ['format', 'json']])
  assert.equal(requested.url.hash, '')
  assert.equal(requested.options.redirect, 'error')
  assert.equal(result.status, 'ok')
  assert.deepEqual(result.cities.map(city => city.id), [1234, 1, 2, 3, 4, 5])
  assert.deepEqual(result.cities[0], aqiCity)
})

test('AQI lookup distinguishes empty, invalid, timeout and private upstream errors', async () => {
  function lookup(fetchImpl, payload = { query: 'Nanjing', language: 'es' }) {
    return searchAirCities(payload, { fetchImpl, timeoutMs: 10 })
  }
  for (const query of ['', 'a', 'a'.repeat(81), 'aa\nbb', null]) {
    let called = false
    assert.deepEqual(await lookup(() => { called = true }, { query }), { status: 'invalid', cities: [] })
    assert.equal(called, false)
  }
  assert.equal((await lookup(url => {
    assert.equal(url.searchParams.get('language'), 'en')
    return Response.json({})
  })).status, 'empty')
  assert.equal((await lookup(() => Response.json({ results: [] }))).status, 'empty')
  for (const fail of [() => { throw Error('sensitive query') }, () => new Response('sensitive body', { status: 503 }),
    () => Response.json({ error: true, reason: 'sensitive reason' }), () => Response.json([]),
    () => new Response('not-json'), () => Response.json({ results: {} }),
    () => Response.json({ debug: 'a'.repeat(128 * 1024) })]) {
    assert.deepEqual(await lookup(fail), { status: 'error', cities: [] })
  }
  const timeout = await lookup(async (_url, { signal }) => new Promise((resolve, reject) => {
    // A live HTTP connection would keep the event loop alive while AbortSignal.timeout fires.
    const keepAlive = setTimeout(resolve, 1000)
    signal.addEventListener('abort', () => { clearTimeout(keepAlive); reject(signal.reason) }, { once: true })
  }))
  assert.deepEqual(timeout, { status: 'timeout', cities: [] })
})

test('settings survive a round trip; a damaged file falls back to defaults', () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-'))
  try {
    const file = path.join(dir, 'config.json')
    const next = {
      ...defaultConfig(),
      enabled: true,
      transport: 'ble',
      bleAddress: '44:BD:8D:77:B4:DA',
      comPort: 'COM9',
      diagnostics: true,
      gitWatchDir: path.join(dir, 'local repo'),
      python: 'C:\\Python314\\python.exe',
    }
    writeConfig(next, file)
    assert.deepEqual(readConfig(file), next)
    writeFileSync(file, JSON.stringify({ enabled: true, comPort: 'COM9' }), 'utf8')
    assert.equal(readConfig(file).transport, 'usb')
    writeFileSync(file, JSON.stringify({ enabled: true, comPort: '' }), 'utf8')
    assert.equal(readConfig(file).transport, 'none')
    writeFileSync(file, '{not json', 'utf8')
    assert.deepEqual(readConfig(file), defaultConfig())
    assert.deepEqual(readConfig(path.join(dir, 'missing.json')), defaultConfig())
  } finally {
    rmSync(dir, { recursive: true, force: true })
  }
})

test('probePort reports a closed port', async () => {
  assert.equal(await probePort(LISTEN_PORT + 11, 300), false)
})

test('supervisor starts and stops the real bridge', async () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-'))
  const port = 18765
  const service = createBridgeService({ port, file: path.join(dir, 'config.json') })
  try {
    const initial = await service.state()
    assert.equal(initial.status.phase, 'off')
    assert.equal(initial.status.listening, false)
    assert.equal(initial.config.enabled, false)

    await service.save({ enabled: true, comPort: '', python, projectDir, diagnostics: false })
    assert.ok(await waitFor(async () => (await service.state()).status.listening), 'bridge should listen')

    const running = await service.state()
    assert.equal(running.status.phase, 'running')
    assert.ok(running.status.pid > 0)
    assert.deepEqual(readConfig(service.configPath), { ...defaultConfig(), enabled: true, python, projectDir })

    await service.save({ enabled: false })
    const stopped = await service.state()
    assert.equal(stopped.status.phase, 'off')
    assert.equal(stopped.status.pid, null)
    assert.equal(stopped.status.listening, false)
  } finally {
    service.dispose()
    rmSync(dir, { recursive: true, force: true })
  }
})

test('a saved enabled config starts the bridge on load, a disabled one does not', async () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-'))
  const file = path.join(dir, 'config.json')
  try {
    writeConfig({ ...defaultConfig(), enabled: false, python, projectDir }, file)
    const offPort = 18768
    const off = createBridgeService({ port: offPort, file })
    await off.startIfEnabled()
    assert.equal((await off.state()).status.phase, 'off')
    assert.equal(await probePort(offPort, 300), false)
    off.dispose()

    writeConfig({ ...defaultConfig(), enabled: true, comPort: '', python, projectDir }, file)
    const onPort = 18769
    const on = createBridgeService({ port: onPort, file })
    try {
      await on.startIfEnabled()
      assert.ok(await waitFor(async () => (await on.state()).status.listening), 'saved enabled config should start at boot')
      assert.equal((await on.state()).status.phase, 'running')
    } finally {
      on.dispose()
    }
  } finally {
    rmSync(dir, { recursive: true, force: true })
  }
})

test('bridge exits when its stdin closes', async () => {
  const port = 18766
  const proc = spawn(python, [
    '-m', 'host.bridge', '--no-serial', '--listen-port', String(port), '--stop-on-stdin-eof',
  ], { cwd: projectDir, stdio: ['pipe', 'pipe', 'pipe'] })
  let stderr = ''
  proc.stderr.on('data', chunk => { stderr += chunk })
  const exit = new Promise(resolve => proc.on('exit', (code, signal) => resolve({ code, signal })))
  try {
    assert.ok(await waitFor(() => probePort(port, 300)), `bridge should listen\n${stderr}`)
    proc.stdin.end()
    const result = await Promise.race([exit, sleep(6000).then(() => null)])
    assert.notEqual(result, null, `bridge must exit after stdin EOF\n${stderr}`)
    assert.equal(result.code, 0, stderr)
  } finally {
    if (proc.exitCode === null) proc.kill()
  }
})

test('ports() reports detected serial devices or a readable error', async () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-'))
  const service = createBridgeService({ port: 18767, file: path.join(dir, 'config.json') })
  try {
    writeConfig({ ...defaultConfig(), python }, service.configPath)
    const result = await service.ports()
    if (result.error) {
      assert.match(result.error, /Python|pyserial/)
      assert.deepEqual(result.ports, [])
    } else {
      assert.ok(Array.isArray(result.ports))
      for (const port of result.ports) assert.equal(typeof port.device, 'string')
    }
  } finally {
    service.dispose()
    rmSync(dir, { recursive: true, force: true })
  }
})

test('Windows BLE supervisor scans and tracks link state until graceful exit', async t => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-ble-'))
  const port = 18771
  const service = createBridgeService({ port, file: path.join(dir, 'config.json') })
  try {
    if (!(await service.state()).status.bleSupported) return t.skip('requires Windows 10 22H2 or Windows 11')
    const pkg = path.join(dir, 'host')
    const { mkdirSync } = await import('node:fs')
    mkdirSync(pkg)
    writeFileSync(path.join(pkg, '__init__.py'), '')
    writeFileSync(path.join(pkg, 'ble_scan.py'), `import sys
from pathlib import Path
if Path('no-dep').exists(): sys.exit(3)
print('[{"address":"44:bd:8d:77:b4:da","name":"untrusted name"},{"address":"44:BD:8D:77:B4:DA"}]')
`)
    writeFileSync(path.join(pkg, 'bridge.py'), `import sys
from pathlib import Path
assert '--ble' in sys.argv and '--report-ble-status' in sys.argv
assert '--port' not in sys.argv and '--no-serial' not in sys.argv
print('AGENT_BUDDY_BLE_STATUS:retrying')
print('AGENT_BUDDY_BLE_STATUS:connected', file=sys.stderr)
sys.stdin.read()
Path('released').write_text('yes')
`)
    await service.save({ projectDir: dir, transport: 'ble', bleAddress: '44:BD:8D:77:B4:DA' })
    const scan = service.bleDevices({ python })
    assert.equal(service.bleDevices({ python }), scan)
    assert.throws(() => service.bleDevices({ python: ' ' }), /Python 命令不能为空/)
    assert.equal(service.config.python, defaultConfig().python)
    assert.deepEqual(await scan, { devices: [{ address: '44:BD:8D:77:B4:DA', name: 'ESP32 Agent Desk B4DA' }], error: null })
    writeFileSync(path.join(dir, 'no-dep'), '')
    assert.match((await service.bleDevices({ python })).error, /当前 Python 未安装蓝牙依赖/)
    await service.save({ enabled: true, python })
    assert.ok(await waitFor(() => service.status().bleLink === 'connected'
      && service.status().log.includes('AGENT_BUDDY_BLE_STATUS:retrying')),
    'stdout may not change authenticated state')
    const stopped = await service.save({ enabled: false })
    assert.equal(stopped.status.bleLink, null)
    assert.equal(readFileSync(path.join(dir, 'released'), 'utf8'), 'yes')
  } finally {
    if (service.config.enabled) await service.save({ enabled: false })
    service.dispose()
    rmSync(dir, { recursive: true, force: true })
  }
})

test('the relay module still loads with the supervisor wired in', async () => {
  const mod = await import('./dsh-relay/index.js')
  assert.equal(mod.name, 'agent-buddy-dsh-relay')
  assert.deepEqual(mod.inject, ['sessions'])
  assert.equal(typeof mod.apply, 'function')
})

/* ------------------------------------------------------------------ RPC */

const owner = { principal: { kind: 'owner' } }

function harness(peer = owner) {
  const routes = new Map()
  const effects = []
  const connection = {
    admit() {
      return peer && Object.prototype.hasOwnProperty.call(peer, 'rejection')
        ? { rejection: peer.rejection }
        : { peer }
    },
    fetch: {
      register(route) {
        routes.set(route.path, route)
        return () => routes.delete(route.path)
      },
    },
  }
  const scope = {
    get: name => (name === 'connection' ? connection : undefined),
    effect(fn) { effects.push(fn) },
  }
  return { routes, effects, scope, connection }
}

function serviceStub() {
  return {
    calls: [],
    async state() { return { config: { enabled: true }, status: { phase: 'off' } } },
    async save(payload) { this.calls.push(['save', payload]); return { config: payload } },
    async restart() { return { status: { phase: 'running' } } },
    async ports() { return { ports: [], error: null } },
    async bleDevices() { return { devices: [{ address: '44:BD:8D:77:B4:DA', name: 'ESP32 Agent Desk B4DA' }], error: null } },
  }
}

function envelope(payload = {}, rpcId = 'rpc-1') {
  return new Request('http://127.0.0.1/api/agent-buddy/x', {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ type: 'client-request', rpcId, payload }),
  })
}

test('bridge API registers all routes and answers the owner', async () => {
  const { routes, scope } = harness()
  assert.equal(installBridgeApi(scope, serviceStub()), true)
  assert.deepEqual([...routes.keys()].sort(), [
    '/api/agent-buddy/air-cities',
    '/api/agent-buddy/ble-devices',
    '/api/agent-buddy/ports',
    '/api/agent-buddy/restart',
    '/api/agent-buddy/save',
    '/api/agent-buddy/state',
  ])
  for (const route of routes.values()) {
    assert.equal(route.methods[0], 'POST')
    assert.equal(route.requestBody, 'buffered')
  }
  const response = await routes.get('/api/agent-buddy/state').fetch(envelope())
  assert.equal(response.status, 200)
  const body = await response.json()
  assert.equal(body.type, 'server-response')
  assert.equal(body.rpcId, 'rpc-1')
  assert.equal(body.result.ok, true)
  assert.deepEqual(body.result.value, { config: { enabled: true }, status: { phase: 'off' } })
  const scan = await (await routes.get('/api/agent-buddy/ble-devices').fetch(envelope())).json()
  assert.deepEqual(scan.result.value, { devices: [{ address: '44:BD:8D:77:B4:DA', name: 'ESP32 Agent Desk B4DA' }], error: null })
})

test('bridge API admits only the owner and only a valid envelope', async () => {
  const unauthorized = harness({ rejection: 401 })
  installBridgeApi(unauthorized.scope, serviceStub())
  assert.equal((await unauthorized.routes.get('/api/agent-buddy/state').fetch(envelope())).status, 401)

  const stranger = harness({ principal: { kind: 'guest' } })
  installBridgeApi(stranger.scope, serviceStub())
  assert.equal((await stranger.routes.get('/api/agent-buddy/state').fetch(envelope())).status, 403)
  assert.equal((await stranger.routes.get('/api/agent-buddy/ble-devices').fetch(envelope())).status, 403)

  const aborted = harness({ principal: { kind: 'owner' }, signal: { aborted: true } })
  installBridgeApi(aborted.scope, serviceStub())
  assert.equal((await aborted.routes.get('/api/agent-buddy/state').fetch(envelope())).status, 403)

  const ok = harness()
  installBridgeApi(ok.scope, serviceStub())
  const handler = ok.routes.get('/api/agent-buddy/state').fetch
  const broken = new Request('http://127.0.0.1/api/agent-buddy/state', { method: 'POST', body: '{oops' })
  assert.equal((await handler(broken)).status, 400)
  const wrongType = new Request('http://127.0.0.1/api/agent-buddy/state', {
    method: 'POST', body: JSON.stringify({ type: 'something-else' }),
  })
  assert.equal((await handler(wrongType)).status, 400)
})

test('AQI search and settings mutation require an admitted owner and search never saves', async () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-air-api-'))
  let requests = 0
  const file = path.join(dir, 'config.json')
  const service = createBridgeService({ file, geocodeFetch: async () => {
    requests += 1
    return Response.json({ results: [providerCity()] })
  } })
  const searchPath = '/api/agent-buddy/air-cities'
  const savePath = '/api/agent-buddy/save'
  const statePath = '/api/agent-buddy/state'
  const query = { query: 'Nanjing', language: 'zh' }
  try {
    for (const [peer, expected] of [[{ rejection: 401 }, 401], [{ principal: { kind: 'guest' } }, 403],
      [{ principal: { kind: 'agent' } }, 403], [{ ...owner, signal: AbortSignal.abort() }, 403]]) {
      const { scope, routes } = harness(peer)
      installBridgeApi(scope, service)
      for (const [path, args] of [[searchPath, query], [savePath, { airCity: aqiCity }], [statePath, {}]]) {
        assert.equal((await routes.get(path).fetch(envelope(args))).status, expected)
      }
    }
    assert.equal(requests, 0)
    assert.equal(service.config.airCity, null)
    const { scope, routes } = harness()
    installBridgeApi(scope, service)
    const search = routes.get(searchPath).fetch
    const response = await search(envelope({ args: query }))
    assert.equal(response.headers.get('Cache-Control'), 'no-store')
    const body = await response.json()
    assert.deepEqual(body.result.value, { status: 'ok', cities: [aqiCity] })
    assert.equal(requests, 1)
    assert.equal(service.config.airCity, null)
    assert.throws(() => readFileSync(file), { code: 'ENOENT' })
    const save = routes.get(savePath).fetch
    await save(envelope({ airCity: body.result.value.cities[0] }))
    assert.equal(requests, 1)
    assert.deepEqual(readConfig(file).airCity, aqiCity)
    const state = await routes.get(statePath).fetch(envelope())
    assert.equal(state.headers.get('Cache-Control'), 'no-store')
    assert.deepEqual((await state.json()).result.value.config.airCity, aqiCity)
    await save(envelope({ airCity: null }))
    assert.equal(readConfig(file).airCity, null)
  } finally {
    service.dispose()
    rmSync(dir, { recursive: true, force: true })
  }
})

test('AQI lookup cancels when its admitted owner ceases to be valid', async () => {
  const dir = mkdtempSync(path.join(tmpdir(), 'abb-air-abort-'))
  const peerController = new AbortController()
  let start
  const lookupStarted = new Promise(resolve => { start = resolve })
  const service = createBridgeService({ file: path.join(dir, 'config.json'), geocodeFetch: async (_url, { signal }) => {
    start(signal)
    return new Promise((_resolve, reject) => {
      signal.addEventListener('abort', () => reject(new Error('private upstream reason')), { once: true })
    })
  } })
  try {
    const { scope, routes } = harness({ ...owner, signal: peerController.signal })
    installBridgeApi(scope, service)
    const lookup = routes.get('/api/agent-buddy/air-cities').fetch(envelope({ query: 'private query' }))
    const fetchSignal = await lookupStarted
    assert.equal(fetchSignal.aborted, false)
    peerController.abort()
    assert.equal(fetchSignal.aborted, true)
    const response = await lookup
    assert.equal(response.status, 403)
    assert.equal(await response.text(), 'forbidden')
    assert.deepEqual(service.status().log, [])
  } finally {
    service.dispose()
    rmSync(dir, { recursive: true, force: true })
  }
})

test('bridge API unwraps args and turns thrown errors into results', async () => {
  const service = serviceStub()
  const active = harness()
  installBridgeApi(active.scope, service)
  const save = active.routes.get('/api/agent-buddy/save').fetch

  const response = await save(envelope({ args: { enabled: false, comPort: 'COM7' } }))
  const body = await response.json()
  assert.equal(body.result.ok, true)
  assert.deepEqual(service.calls.pop(), ['save', { enabled: false, comPort: 'COM7' }])

  service.save = async () => {
    throw Object.assign(new Error('串口名不合法'), { code: 'invalid' })
  }
  const failed = await (await save(envelope({ enabled: true }))).json()
  assert.equal(failed.result.ok, false)
  assert.equal(failed.result.error.code, 'agent-buddy/invalid')
  assert.equal(failed.result.error.message, '串口名不合法')
})

test('bridge API reports missing connection support instead of throwing', () => {
  const scope = { get: () => undefined, effect() {} }
  assert.equal(installBridgeApi(scope, serviceStub()), false)
})

/* --------------------------------------------------------------- client */

function fakeReact(snapshot) {
  const createElement = (type, props, ...children) => ({
    type,
    props: props || {},
    children: children.length ? children : undefined,
  })
  return {
    createElement,
    useState: initial => [typeof initial === 'function' ? initial() : initial, () => {}],
    useEffect: () => {},
    useRef: value => ({ current: value === undefined ? null : value }),
    useId: () => 'test-description',
    useReducer: (_reducer, initial) => [initial, () => {}],
    // Render with the bridge snapshot and actual injected locale snapshot.
    useSyncExternalStore: (_subscribe, get) => get().active ? get() : snapshot,
  }
}

/** Minimal renderer: function components are called, host elements walked for text. */
function renderText(node, out = [], depth = 0) {
  if (depth > 40 || node === null || node === undefined || node === false) return out
  if (typeof node === 'string' || typeof node === 'number') {
    out.push(String(node))
    return out
  }
  if (Array.isArray(node)) {
    for (const child of node) renderText(child, out, depth + 1)
    return out
  }
  if (typeof node.type === 'function') {
    renderText(node.type(node.props), out, depth + 1)
    return out
  }
  for (const child of node.children || []) renderText(child, out, depth + 1)
  return out
}

function loadClientBundle() {
  const source = readFileSync(new URL('./dsh-relay/client/client.js', import.meta.url), 'utf8')
  let exposed = null
  const appended = []
  const previousWindow = globalThis.window
  const previousDocument = globalThis.document
  globalThis.window = { __ModuleLoader__: { load: entry => { exposed = entry } } }
  globalThis.document = {
    head: { appendChild: node => appended.push(node) },
    createElement: () => ({
      attributes: {},
      setAttribute(name, value) { this.attributes[name] = value },
      removed: false,
      remove() { this.removed = true },
    }),
    querySelector: () => null,
  }
  vm.runInThisContext(source, { filename: 'client.js' })
  return {
    exposed,
    appended,
    restore() {
      globalThis.window = previousWindow
      globalThis.document = previousDocument
    },
  }
}

/** Mount the plugin exactly like the DSH client loader does (factory + apply). */
function mountClient(snapshot, active = 'zh') {
  const bundle = loadClientBundle()
  try {
    assert.ok(bundle.exposed, 'client bundle must register with the module loader')
    const registrations = []
    const slots = {
      inject(_name, register) {
        assert.equal(typeof register, 'function')
        register()
      },
      register(definition, component) {
        registrations.push({ definition, component })
        return () => {}
      },
    }
    const connection = {
      rpc: {
        call: async () => ({ ok: true, value: { snapshot } }),
      },
    }
    const effects = []
    let dictionaries
    const locale = {
      register(namespace, dict) {
        assert.equal(namespace, 'agent-buddy-air-city')
        dictionaries = dict
        return () => { dictionaries = undefined }
      },
      bind: () => (key, params = {}) => (dictionaries[active]?.[key] ?? dictionaries.en[key])
        .replace(/\{(\w+)\}/g, (_, name) => params[name]),
      subscribe() { return () => {} },
      getSnapshot() { return { active } },
    }
    const services = { slots, connection, locale }
    const ctx = {
      get: name => services[name],
      effect(fn) { effects.push(fn()) },
    }
    const plugin = bundle.exposed.factory(name => {
      assert.equal(name, 'react')
      return fakeReact(snapshot)
    })
    plugin.apply(ctx)
    const section = () => registrations.find(entry => entry.definition.name === 'settings.section').component
    return { plugin, registrations, appended: bundle.appended, effects, section, snapshot }
  } finally {
    bundle.restore()
  }
}

test('Agent-Desk display metadata preserves the installed bundle ID', () => {
  const read = relative => JSON.parse(readFileSync(path.join(here, 'dsh-relay', relative), 'utf8'))
  const manifest = read('package.json')
  assert.equal(manifest.name, '@local/agent-buddy-dsh-relay')
  assert.match(manifest.description, /Agent-Desk/)
  for (const language of ['zh', 'en']) {
    const { meta } = read(`locale/${language}.json`)
    assert.equal(meta.title, 'Agent-Desk')
    assert.match(meta.description, /Agent-Desk/)
    assert.doesNotMatch(meta.description, /Agent[ -]Buddy/)
  }
})

test('client bundle registers a settings section and its icon', () => {
  const mounted = mountClient({ phase: 'loading', data: null, error: null, busy: false })
  assert.equal(mounted.plugin.inject.join(','), 'slots,connection,locale')
  assert.equal(mounted.appended.length, 1)
  assert.equal(mounted.appended[0].attributes['data-plugin-css'], '@local/agent-buddy-dsh-relay')
  const section = mounted.registrations.find(entry => entry.definition.name === 'settings.section')
  assert.ok(section)
  assert.equal(section.definition.id, 'agent-buddy-bridge')
  assert.equal(section.definition.label, 'Agent-Desk')
  assert.equal(section.definition.order, 46)
  assert.ok(mounted.registrations.some(entry => entry.definition.name === 'settings.section.icon'))
  assert.match(renderText(section.component()).join(' '), /Agent-Desk 桥接/)
})

test('client section renders loading, running and error states', () => {
  const sectionOf = mounted => mounted.registrations
    .find(entry => entry.definition.name === 'settings.section').component

  const loading = mountClient({ phase: 'loading', data: null, error: null, busy: false })
  assert.match(renderText(sectionOf(loading)()).join(' '), /正在读取桥接状态/)

  const data = {
    config: { enabled: true, comPort: 'COM7', python: 'python', projectDir: projectDir, diagnostics: false },
    status: {
      phase: 'running', pid: 4321, startedAt: Date.now() - 65000, exitCode: null, message: null,
      log: ['serial open COM7', 'frame 120 bytes'], port: 8765,
      configPath: path.join(tmpdir(), 'agent-buddy-bridge.json'), version: '0.4.0',
    },
    version: '0.4.0',
  }
  const running = mountClient({ phase: 'ready', data, error: null, busy: false })
  const runningText = renderText(sectionOf(running)()).join(' ')
  assert.match(runningText, /运行中/)
  assert.match(runningText, /待推送卡 · Git 仓库/)
  assert.match(runningText, /PID 4321/)
  assert.match(runningText, /COM7/)
  assert.match(runningText, /1 分钟/)
  assert.match(runningText, /frame 120 bytes/)
  assert.match(runningText, /v0\.4\.0/)

  const failing = mountClient({
    phase: 'ready',
    data: { ...data, status: { ...data.status, phase: 'error', pid: null, message: '桥接进程已退出（exit 2）' } },
    error: null,
    busy: false,
  })
  const failingText = renderText(sectionOf(failing)()).join(' ')
  assert.match(failingText, /异常退出/)
  assert.match(failingText, /exit 2/)
})

test('client distinguishes running bridge and authenticated BLE link', () => {
  const config = { ...defaultConfig(), enabled: true, transport: 'ble', bleAddress: '44:BD:8D:77:B4:DA' }
  const status = { phase: 'running', bleSupported: true, pid: 42, port: 8765 }
  const render = patch => renderText(mountClient({ data: { config, status: { ...status, ...patch } } }).section()()).join(' ')
  assert.match(render({ bleLink: 'waiting' }), /PID 42.*蓝牙链路.*等待设备/)
  assert.match(render({ bleLink: 'connected' }), /蓝牙链路.*已连接/)
  assert.match(render({ bleLink: 'retrying' }), /蓝牙链路.*正在重试/)
  assert.match(render({ phase: 'off', external: true, pid: null }), /先关闭命令行里手动启动的桥接/)
  assert.match(render({}), /扫描设备/)
  assert.match(render({}), /PIN 只在 Windows 输入/)
})

test('AQI field renders the off default and localizes confirmed city labels', () => {
  const config = { ...defaultConfig(), enabled: false }
  const snapshot = { data: { config, status: { phase: 'off' } } }
  const zh = renderText(mountClient(snapshot).section()()).join(' ')
  assert.match(zh, /空气质量 · 城市.*可选，默认关闭.*搜索城市.*已关闭 · 未选择城市/)
  const en = renderText(mountClient({ data: { ...snapshot.data, config: { ...config, airCity: aqiCity } } }, 'en').section()()).join(' ')
  assert.match(en, /Air quality · City.*Open-Meteo.*Search cities.*Selected: 南京 · 江苏 · 中国.*Remove city/)
})

test('AQI search state discards edited, cleared and out-of-order completions and distinguishes duplicates', () => {
  const done = revision => ({ type: 'done', revision, result: { status: 'ok', cities: [aqiCity] } })
  const start = (state, revision, query) => airSearchReducer(state, { type: 'search', revision, query, language: 'zh' })
  const first = start(initialAirSearch, 1, 'Nanjing')
  const edit = airSearchReducer(first, { type: 'edit', revision: 2, query: '南京' })
  assert.equal(airSearchReducer(edit, done(1)), edit)
  const second = start(edit, 3, '南京')
  assert.equal(airSearchReducer(second, done(1)), second)
  const completed = airSearchReducer(second, done(3))
  assert.equal(completed.status, 'ok')
  assert.deepEqual(completed.cities, [aqiCity])
  const cleared = airSearchReducer(completed, { type: 'clear', revision: 4 })
  assert.equal(airSearchReducer(cleared, done(3)), cleared)
  assert.deepEqual([cleared.query, cleared.cities], ['', []])
  const choices = airCityChoices([aqiCity, { ...aqiCity, id: 42, admin: '福建' },
    { ...aqiCity, id: 43, lat: 33 }], ' · ')
  assert.deepEqual(choices.map(c => c.label), ['南京 · 江苏 · 中国', '南京 · 福建 · 中国', '南京 · 江苏 · 中国'])
  assert.notEqual(choices[0].detail, choices[2].detail)
  assert.equal(choices[1].detail, '')
})

test('built client bundle matches its sources', () => {
  const read = file => readFileSync(new URL(`./dsh-relay/${file}`, import.meta.url), 'utf8').replace(/\r\n/g, '\n')
  const source = read('client/client-source.js')
  const css = read('client/ui.css')
  const airState = read('client/air-city-state.js').replace(/^export /gm, '')
  const dictionaries = Object.fromEntries(['en', 'zh'].map(language =>
    [language, JSON.parse(read(`locale/${language}.json`)).airCity]))
  const expected =
    "window.__ModuleLoader__.load({\n id: '@local/agent-buddy-dsh-relay',\n factory(require) {\n" +
    ' const CSS_TEXT = ' + JSON.stringify(css) + ';\n' +
    ' const AIR_LOCALES = ' + JSON.stringify(dictionaries) + ';\n' +
    airState + '\n' + source + '\n }\n});\n'
  const built = readFileSync(new URL('./dsh-relay/client/client.js', import.meta.url), 'utf8')
  assert.equal(built, expected, 'run `node host/dsh-relay/client/build.mjs` after editing the client')
})
