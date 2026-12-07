/**
 * ESP32 Agent Desk bridge supervisor.
 *
 * The relay half of this bundle posts sanitized activity to a loopback port owned
 * by the Python bridge (`host/bridge.py`). This module owns that bridge process:
 * it reads a small JSON settings file, spawns and stops the child, keeps a bounded
 * log, and exposes the state the settings page renders.
 *
 * Settings live in a plain JSON file rather than in the Cordis patch because the
 * patch belongs to the profile and this file also has to be readable before the
 * plugin runs (to decide whether the bridge should start at boot).
 */
import { execFile, spawn } from 'node:child_process'
import { existsSync, mkdirSync, readFileSync, renameSync, statSync, writeFileSync } from 'node:fs'
import { connect } from 'node:net'
import os from 'node:os'
import path from 'node:path'
import { StringDecoder } from 'node:string_decoder'
import { fileURLToPath } from 'node:url'
import { normalizeAirCity, searchAirCities } from './air-city.js'

export const LISTEN_PORT = 8765
export const LOG_LIMIT = 80

const STOP_TIMEOUT_MS = 3000
const PROBE_TIMEOUT_MS = 400
const SCAN_TIMEOUT_MS = 8000
const MAX_LOG_LINE = 300
const CONTROL_CHARS = /[\u0000-\u001f\u007f]/
const COM_PORT = /^(?:COM\d{1,3}|\/dev\/tty[A-Za-z0-9._-]{1,60})$/i
const BLE_ADDRESS = /^(?:[\da-f]{2}:){5}[\da-f]{2}$/i
const TRANSPORTS = new Set(['none', 'usb', 'ble'])
const transportOf = config => TRANSPORTS.has(config.transport) ? config.transport : config.comPort ? 'usb' : 'none'
// Windows 10 22H2 (19045) and Windows 11 use the tested WinRT GATT path.
const BLE_SUPPORTED = process.platform === 'win32' && Number(os.release().split('.')[2]) >= 19045
const BLE_PLATFORM_HINT = 'Agent-Desk 蓝牙桥接需要 Windows 10 22H2 或 Windows 11'

const fail = message => Object.assign(new Error(message), { code: 'invalid' })

/** Project root that holds the `host` Python package. */
export function defaultProjectDir() {
  const override = process.env.AGENT_BUDDY_PROJECT_DIR
  if (override && override.trim()) return path.resolve(override.trim())
  return path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..')
}

export function defaultConfigPath() {
  const override = process.env.AGENT_BUDDY_BRIDGE_CONFIG
  if (override && override.trim()) return path.resolve(override.trim())
  const home = process.env.DSH_HOME || path.join(os.homedir(), '.dsh')
  return path.join(home, 'agent-buddy-bridge.json')
}

export function defaultConfig() {
  return {
    enabled: false,
    transport: 'none',
    comPort: '',
    bleAddress: '',
    python: 'python',
    projectDir: defaultProjectDir(),
    diagnostics: false,
    gitWatchDir: '',
    airCity: null,
  }
}

const unquote = value => value.replace(/^"(.*)"$/, '$1').trim()

function normalizePython(raw) {
  if (typeof raw !== 'string' || !raw.trim()) throw fail('Python 命令不能为空')
  const value = unquote(raw)
  if (!value || value.length > 260 || CONTROL_CHARS.test(value)) throw fail('Python 命令不合法')
  if (value.includes('"')) throw fail('Python 路径里不要带引号')
  return value
}

function normalizeGitWatchDir(raw) {
  if (typeof raw !== 'string' || CONTROL_CHARS.test(raw)) throw fail('Git 仓库目录不合法')
  const value = unquote(raw.trim())
  if (!value) return ''
  const localAbsolute = process.platform === 'win32'
    ? /^[A-Za-z]:[\\/]/.test(value)
    : path.isAbsolute(value) && !value.startsWith('//')
  if (!localAbsolute || value.length > 4096 || value.includes('"')) {
    throw fail('请输入本机 Git 仓库根目录的绝对路径，或留空关闭')
  }
  return path.normalize(value)
}

/** Lenient read: a damaged or hand-edited file falls back to defaults field by field. */
export function readConfig(file = defaultConfigPath()) {
  let raw
  try {
    raw = readFileSync(file, 'utf8')
  } catch {
    return defaultConfig()
  }
  let parsed
  try {
    parsed = JSON.parse(raw)
  } catch {
    return defaultConfig()
  }
  const base = defaultConfig()
  if (parsed === null || typeof parsed !== 'object' || Array.isArray(parsed)) return base
  if (typeof parsed.enabled === 'boolean') base.enabled = parsed.enabled
  if (typeof parsed.diagnostics === 'boolean') base.diagnostics = parsed.diagnostics
  if (typeof parsed.comPort === 'string' && COM_PORT.test(parsed.comPort.trim())) base.comPort = parsed.comPort.trim()
  base.transport = transportOf({ transport: parsed.transport, comPort: base.comPort })
  if (typeof parsed.bleAddress === 'string' && BLE_ADDRESS.test(parsed.bleAddress.trim())) {
    base.bleAddress = parsed.bleAddress.trim().toUpperCase()
  }
  if (typeof parsed.python === 'string' && parsed.python.trim()) base.python = unquote(parsed.python)
  if (typeof parsed.projectDir === 'string' && parsed.projectDir.trim()) base.projectDir = path.resolve(unquote(parsed.projectDir))
  if ('gitWatchDir' in parsed) {
    try { base.gitWatchDir = normalizeGitWatchDir(parsed.gitWatchDir) } catch { /* leave disabled */ }
  }
  base.airCity = normalizeAirCity(parsed.airCity) ?? null
  return base
}

export function writeConfig(config, file = defaultConfigPath()) {
  mkdirSync(path.dirname(file), { recursive: true })
  const body = `${JSON.stringify({
    enabled: config.enabled === true,
    transport: transportOf(config),
    comPort: config.comPort || '',
    bleAddress: config.bleAddress || '',
    python: config.python,
    projectDir: config.projectDir,
    diagnostics: config.diagnostics === true,
    gitWatchDir: config.gitWatchDir || '',
    airCity: normalizeAirCity(config.airCity) ?? null,
  }, null, 2)}\n`
  const temp = `${file}.${process.pid}.tmp`
  writeFileSync(temp, body, { encoding: 'utf8', mode: 0o600 })
  renameSync(temp, file)
}

/** Strict merge used by the settings page: rejects anything the bridge cannot use. */
export function applyPatch(base, patch) {
  if (patch === undefined || patch === null) return { ...base }
  if (typeof patch !== 'object' || Array.isArray(patch)) throw fail('设置格式不正确')
  const next = { ...base }
  if ('enabled' in patch) {
    if (typeof patch.enabled !== 'boolean') throw fail('“启用”必须是开关值')
    next.enabled = patch.enabled
  }
  if ('diagnostics' in patch) {
    if (typeof patch.diagnostics !== 'boolean') throw fail('“诊断日志”必须是开关值')
    next.diagnostics = patch.diagnostics
  }
  if ('comPort' in patch) {
    if (typeof patch.comPort !== 'string') throw fail('串口必须是文本')
    const value = patch.comPort.trim()
    if (value !== '' && (!COM_PORT.test(value) || value.length > 64)) {
      throw fail(`串口名不合法：「${value}」，格式如 COM7（留空表示不写串口）`)
    }
    next.comPort = value
  }
  if ('transport' in patch) {
    if (!TRANSPORTS.has(patch.transport)) throw fail('不支持的连接方式')
    next.transport = patch.transport
  } else if ('comPort' in patch && transportOf(base) !== 'ble') {
    // An older client used an empty COM port to select HTTP-only mode.
    next.transport = next.comPort ? 'usb' : 'none'
  }
  if ('bleAddress' in patch) {
    if (typeof patch.bleAddress !== 'string') throw fail('蓝牙地址必须是文本')
    const value = patch.bleAddress.trim()
    if (value && !BLE_ADDRESS.test(value)) throw fail('蓝牙地址不合法，格式如 AA:BB:CC:DD:EE:FF')
    next.bleAddress = value.toUpperCase()
  }
  if ('python' in patch) next.python = normalizePython(patch.python)
  if ('projectDir' in patch) {
    if (typeof patch.projectDir !== 'string' || !patch.projectDir.trim()) throw fail('项目目录不能为空')
    const value = path.resolve(unquote(patch.projectDir))
    if (value.length > 260 || CONTROL_CHARS.test(value)) throw fail('项目目录不合法')
    if (!existsSync(value) || !statSync(value).isDirectory()) throw fail(`项目目录不存在：${value}`)
    next.projectDir = value
  }
  if ('gitWatchDir' in patch) next.gitWatchDir = normalizeGitWatchDir(patch.gitWatchDir)
  if ('airCity' in patch) {
    const city = normalizeAirCity(patch.airCity)
    if (city === undefined) throw fail('Invalid AQI city selection.')
    next.airCity = city
  }
  if (next.enabled) validateOutput(next)
  return next
}

function validateOutput(config) {
  switch (transportOf(config)) {
    case 'usb':
      if (!COM_PORT.test(config.comPort || '')) throw fail('请选择 USB 串口，或改为「仅本机接收」')
      break
    case 'ble':
      if (!BLE_SUPPORTED) throw fail(BLE_PLATFORM_HINT)
      if (!BLE_ADDRESS.test(config.bleAddress || '')) throw fail('请先选择或填写开发板的蓝牙地址')
      break
  }
}

/** Arguments for `python -m host.bridge`; exported so tests can assert the exact shape. */
export function bridgeArgs(config, port = LISTEN_PORT) {
  const args = ['-m', 'host.bridge', '--listen-port', String(port), '--stop-on-stdin-eof']
  switch (transportOf(config)) {
    case 'usb': args.push('--port', config.comPort); break
    case 'ble': args.push('--ble', config.bleAddress, '--report-ble-status'); break
    default: args.push('--no-serial')
  }
  if (config.diagnostics) args.push('--diagnostics')
  if (config.gitWatchDir) args.push('--git-watch-dir', config.gitWatchDir)
  const city = normalizeAirCity(config.airCity)
  if (city) args.push('--air-lat', coordinateArg(city.lat), '--air-lon', coordinateArg(city.lon))
  return args
}

// Python argparse recognizes negative decimals as values, but not every
// version accepts negative scientific notation after an option.
const coordinateArg = value => value.toLocaleString('en-US', { useGrouping: false, maximumSignificantDigits: 17 })

function spawnKeyOf(config, port) {
  return JSON.stringify([config.python, config.projectDir, ...bridgeArgs(config, port)])
}

/** True when something already answers on the loopback port. */
export function probePort(port = LISTEN_PORT, timeoutMs = PROBE_TIMEOUT_MS) {
  return new Promise(resolve => {
    let settled = false
    const socket = connect({ host: '127.0.0.1', port })
    const finish = value => {
      if (settled) return
      settled = true
      socket.destroy()
      resolve(value)
    }
    socket.setTimeout(timeoutMs, () => finish(false))
    socket.once('connect', () => finish(true))
    socket.once('error', () => finish(false))
  })
}

function describeSpawnError(error, python) {
  const code = error && error.code
  if (code === 'ENOENT') return `找不到 Python 可执行文件「${python}」——请在设置里填写完整路径，例如 C:\\Python314\\python.exe`
  if (code === 'EACCES') return `没有权限执行「${python}」`
  return String((error && error.message) || error)
}

function describeScanError(error, stderr, python) {
  if (error && error.code === 'ENOENT') return `找不到 Python 可执行文件「${python}」`
  const text = String(stderr || '').trim().split(/\r?\n/).filter(Boolean).pop()
  if (text && /No module named 'serial'|ModuleNotFoundError/.test(text)) return '当前 Python 没有安装 pyserial，请先执行 pip install pyserial'
  if (text) return text
  if (error && error.killed) return '读取串口列表超时'
  return String((error && error.message) || error)
}

/** Enumerate serial ports through pyserial, using the same interpreter the bridge runs with. */
export function scanPorts(python, timeoutMs = SCAN_TIMEOUT_MS) {
  const code = [
    'import json',
    'from serial.tools import list_ports',
    'print(json.dumps([[p.device, p.description or "", p.hwid or ""] for p in list_ports.comports()], ensure_ascii=False))',
  ].join('\n')
  return new Promise((resolve, reject) => {
    execFile(python, ['-c', code], { windowsHide: true, timeout: timeoutMs, maxBuffer: 1 << 20 }, (error, stdout, stderr) => {
      if (error) {
        reject(new Error(describeScanError(error, stderr, python)))
        return
      }
      try {
        const line = String(stdout).trim().split(/\r?\n/).pop() || '[]'
        const rows = JSON.parse(line)
        resolve(rows
          .filter(row => Array.isArray(row) && typeof row[0] === 'string' && row[0])
          .map(([device, description, hwid]) => ({
            device,
            description: typeof description === 'string' ? description : '',
            hwid: typeof hwid === 'string' ? hwid : '',
          })))
      } catch {
        reject(new Error('串口列表解析失败'))
      }
    })
  })
}

export function scanBleDevices(config, timeoutMs = SCAN_TIMEOUT_MS) {
  if (!BLE_SUPPORTED) return Promise.reject(new Error(BLE_PLATFORM_HINT))
  return new Promise((resolve, reject) => {
    execFile(config.python, ['-m', 'host.ble_scan'], {
      cwd: config.projectDir, windowsHide: true, timeout: timeoutMs, maxBuffer: 16384,
    }, (error, stdout) => {
      if (error) {
        const hint = error.killed ? '蓝牙扫描超时，请重试'
          : error.code === 3 ? '当前 Python 未安装蓝牙依赖，请先安装 host/requirements-ble.txt'
          : error.code === 4 ? BLE_PLATFORM_HINT
          : error.code === 5 ? '扫描失败，请确认 Windows 蓝牙已开启，设备近在附近'
          : error.code === 'ENOENT' ? '找不到 Python 或 项目目录，请检查设置'
          : '蓝牙扫描无法运行，请检查 Python 和 项目目录'
        reject(new Error(hint))
        return
      }
      try {
        const rows = JSON.parse(stdout)
        if (!Array.isArray(rows) || rows.length > 16) throw new Error()
        const seen = new Set()
        const devices = []
        for (const row of rows) {
          if (!row || typeof row.address !== 'string' || !BLE_ADDRESS.test(row.address)) throw new Error()
          const address = row.address.toUpperCase()
          if (seen.has(address)) continue
          seen.add(address)
          devices.push({ address, name: `ESP32 Agent Desk ${address.slice(-5).replace(':', '')}` })
        }
        resolve(devices)
      } catch {
        reject(new Error('蓝牙扫描结果格式不正确'))
      }
    })
  })
}

function readVersion() {
  try {
    return JSON.parse(readFileSync(new URL('./package.json', import.meta.url), 'utf8')).version || ''
  } catch {
    return ''
  }
}

/**
 * Owns the single bridge child process. All methods are safe to call repeatedly;
 * `state()` is the only one the settings page needs for polling.
 */
export function createBridgeService({ port = LISTEN_PORT, file = defaultConfigPath(), geocodeFetch } = {}) {
  let config = readConfig(file)
  const airLookup = new AbortController()
  const configSnapshot = () => ({ ...config, airCity: normalizeAirCity(config.airCity) ?? null })
  let child = null
  let bleLink = null
  let scanInFlight = null
  let lifecycle = Promise.resolve()
  let phase = 'off' // off | starting | running | stopping | error
  let message = null
  let exitCode = null
  let startedAt = null
  let stopping = false
  let disposed = false
  const logs = []
  const version = readVersion()

  function pushLog(line) {
    const text = String(line).replace(/[\u0000-\u0008\u000b-\u001f\u007f]/g, '').replace(/\s+$/, '')
    if (!text.trim()) return
    logs.push(text.length > MAX_LOG_LINE ? `${text.slice(0, MAX_LOG_LINE)}…` : text)
    if (logs.length > LOG_LIMIT) logs.splice(0, logs.length - LOG_LIMIT)
  }

  function status() {
    return {
      phase,
      pid: child ? child.pid : null,
      startedAt,
      exitCode,
      message,
      log: logs.slice(),
      port,
      configPath: file,
      version,
      bleSupported: BLE_SUPPORTED,
      bleLink,
    }
  }

  function wire(proc, hasAirCity) {
    function streamLines(stream, isStderr) {
      const decoder = new StringDecoder('utf8')
      let buffer = ''
      let discarding = false
      const line = text => {
        // In particular, older host.bridge CLIs echo unknown arguments and their values.
        if (hasAirCity && /--air-(?:lat|lon)\b/.test(text)) {
          if (text.includes('unrecognized arguments')) pushLog('桥接程序不支持 AQI 设置，请更新 Python 桥接。')
          return
        }
        const statusMatch = isStderr && /^AGENT_BUDDY_BLE_STATUS:(waiting|connected|retrying)\r?$/.exec(text)
        if (statusMatch && child === proc && bleLink !== null) bleLink = statusMatch[1]
        else pushLog(text)
      }
      stream.on('data', chunk => {
        buffer += decoder.write(chunk)
        let index
        while ((index = buffer.indexOf('\n')) >= 0) {
          if (!discarding) line(buffer.slice(0, index))
          discarding = false
          buffer = buffer.slice(index + 1)
        }
        if (buffer.length > 2000) {
          // Don't log fragments of a long diagnostic that may contain AQI arguments.
          if (hasAirCity) discarding = true
          else pushLog(buffer)
          buffer = ''
        }
      })
      stream.on('end', () => {
        buffer += decoder.end()
        if (buffer && !discarding) line(buffer)
      })
    }
    streamLines(proc.stdout, false)
    streamLines(proc.stderr, true)
    if (proc.stdin) proc.stdin.on('error', () => {})
    proc.on('spawn', () => {
      if (child === proc) phase = 'running'
    })
    proc.on('error', error => {
      if (child !== proc) return
      child = null
      bleLink = null
      stopping = false
      phase = 'error'
      message = describeSpawnError(error, config.python)
      startedAt = null
    })
    proc.on('exit', (code, signal) => {
      if (child !== proc) return
      child = null
      bleLink = null
      exitCode = typeof code === 'number' ? code : null
      startedAt = null
      if (stopping) {
        stopping = false
        phase = 'off'
        message = null
        return
      }
      if (code === 0) {
        phase = 'off'
        message = null
        return
      }
      phase = 'error'
      message = `桥接进程已退出（${code === null ? `signal ${signal}` : `exit ${code}`}），详情见下方日志`
    })
  }

  async function start() {
    if (disposed || child || !config.enabled) return
    validateOutput(config)
    const occupied = await probePort(port)
    if (disposed) return
    if (occupied) {
      phase = 'off'
      message = `127.0.0.1:${port} 已有进程在监听，可能是手动启动的桥接；请先关闭它`
      startedAt = null
      return
    }
    phase = 'starting'
    message = null
    exitCode = null
    startedAt = Date.now()
    let proc
    try {
      proc = spawn(config.python, bridgeArgs(config, port), {
        cwd: config.projectDir,
        windowsHide: true,
        stdio: ['pipe', 'pipe', 'pipe'],
        env: { ...process.env, PYTHONUNBUFFERED: '1', PYTHONIOENCODING: 'utf-8' },
      })
    } catch (error) {
      phase = 'error'
      message = describeSpawnError(error, config.python)
      startedAt = null
      return
    }
    child = proc
    bleLink = transportOf(config) === 'ble' ? 'waiting' : null
    wire(proc, !!config.airCity)
  }

  async function stop() {
    const proc = child
    if (!proc) {
      phase = 'off'
      message = null
      startedAt = null
      return
    }
    stopping = true
    phase = 'stopping'
    await new Promise(resolve => {
      let done = false
      const finish = () => {
        if (done) return
        done = true
        clearTimeout(timer)
        resolve()
      }
      const timer = setTimeout(() => {
        try {
          proc.kill('SIGKILL')
        } catch {}
        finish()
      }, bleLink === null ? STOP_TIMEOUT_MS : 13000)
      proc.once('exit', finish)
      proc.once('error', finish)
      try {
        proc.stdin.end()
      } catch {}
    })
    if (child === proc) child = null
    bleLink = null
    stopping = false
    phase = 'off'
    message = null
    startedAt = null
  }

  async function state() {
    const listening = await probePort(port)
    return {
      config: configSnapshot(),
      status: { ...status(), listening, external: listening && !child },
    }
  }

  function enqueue(operation) {
    const result = lifecycle.then(operation)
    lifecycle = result.catch(() => {})
    return result
  }

  function save(patch) {
    return enqueue(async () => {
      if (disposed) throw fail('桥接插件已停止')
      const next = applyPatch(config, patch)
      if (next.enabled) validateOutput(next)
      writeConfig(next, file)
      const previous = config
      if (!next.enabled || (child && spawnKeyOf(previous, port) !== spawnKeyOf(next, port))) await stop()
      config = next
      if (next.enabled && !child) await start()
      return state()
    })
  }

  function restart() {
    return enqueue(async () => {
      if (!config.enabled || disposed) throw fail('桥接当前未启用，请先打开「启用」并保存')
      await stop()
      await start()
      return state()
    })
  }

  /** Port enumeration never rejects: the page renders the error inline. */
  async function ports() {
    try {
      return { ports: await scanPorts(config.python), error: null }
    } catch (error) {
      return { ports: [], error: String((error && error.message) || error) }
    }
  }

  function bleDevices(patch = {}) {
    const python = 'python' in patch ? normalizePython(patch.python) : config.python
    if (scanInFlight) return scanInFlight.python === python ? scanInFlight.result
      : Promise.resolve({ devices: [], error: '已有一次蓝牙扫描在运行，请稍后重试' })
    const result = scanBleDevices({ ...config, python })
      .then(devices => ({ devices, error: null }), error => ({ devices: [], error: error.message }))
      .finally(() => { scanInFlight = null })
    scanInFlight = { python, result }
    return result
  }

  function airCities(payload, requestSignal, peerSignal) {
    return searchAirCities(payload, {
      fetchImpl: geocodeFetch,
      signal: AbortSignal.any([airLookup.signal, requestSignal, peerSignal].filter(Boolean)),
    })
  }

  function startIfEnabled() {
    return enqueue(async () => {
      if (!config.enabled || disposed) return
      try {
        await start()
      } catch (error) {
        phase = 'error'
        message = String((error && error.message) || error)
        pushLog(`启动失败：${message}`)
      }
    })
  }

  function dispose() {
    disposed = true
    airLookup.abort()
    void enqueue(stop)
  }

  return {
    port,
    configPath: file,
    state,
    save,
    restart,
    ports,
    bleDevices,
    airCities,
    startIfEnabled,
    dispose,
    status,
    get config() {
      return configSnapshot()
    },
  }
}
