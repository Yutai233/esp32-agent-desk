/**
 * Agent Buddy bridge supervisor.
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

export const LISTEN_PORT = 8765
export const LOG_LIMIT = 80

const STOP_TIMEOUT_MS = 3000
const PROBE_TIMEOUT_MS = 400
const SCAN_TIMEOUT_MS = 8000
const MAX_LOG_LINE = 300
const CONTROL_CHARS = /[\u0000-\u001f\u007f]/
const COM_PORT = /^(?:COM\d{1,3}|\/dev\/tty[A-Za-z0-9._-]{1,60})$/i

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
    comPort: '',
    python: 'python',
    projectDir: defaultProjectDir(),
    diagnostics: false,
    gitWatchDir: '',
  }
}

const unquote = value => value.replace(/^"(.*)"$/, '$1').trim()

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
  if (typeof parsed.python === 'string' && parsed.python.trim()) base.python = unquote(parsed.python)
  if (typeof parsed.projectDir === 'string' && parsed.projectDir.trim()) base.projectDir = path.resolve(unquote(parsed.projectDir))
  if ('gitWatchDir' in parsed) {
    try { base.gitWatchDir = normalizeGitWatchDir(parsed.gitWatchDir) } catch { /* leave disabled */ }
  }
  return base
}

export function writeConfig(config, file = defaultConfigPath()) {
  mkdirSync(path.dirname(file), { recursive: true })
  const body = `${JSON.stringify({
    enabled: config.enabled === true,
    comPort: config.comPort || '',
    python: config.python,
    projectDir: config.projectDir,
    diagnostics: config.diagnostics === true,
    gitWatchDir: config.gitWatchDir || '',
  }, null, 2)}\n`
  const temp = `${file}.${process.pid}.tmp`
  writeFileSync(temp, body, 'utf8')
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
  if ('python' in patch) {
    if (typeof patch.python !== 'string' || !patch.python.trim()) throw fail('Python 命令不能为空')
    const value = unquote(patch.python)
    if (!value || value.length > 260 || CONTROL_CHARS.test(value)) throw fail('Python 命令不合法')
    if (value.includes('"')) throw fail('Python 路径里不要带引号')
    next.python = value
  }
  if ('projectDir' in patch) {
    if (typeof patch.projectDir !== 'string' || !patch.projectDir.trim()) throw fail('项目目录不能为空')
    const value = path.resolve(unquote(patch.projectDir))
    if (value.length > 260 || CONTROL_CHARS.test(value)) throw fail('项目目录不合法')
    if (!existsSync(value) || !statSync(value).isDirectory()) throw fail(`项目目录不存在：${value}`)
    next.projectDir = value
  }
  if ('gitWatchDir' in patch) next.gitWatchDir = normalizeGitWatchDir(patch.gitWatchDir)
  return next
}

/** Arguments for `python -m host.bridge`; exported so tests can assert the exact shape. */
export function bridgeArgs(config, port = LISTEN_PORT) {
  const args = ['-m', 'host.bridge', '--listen-port', String(port), '--stop-on-stdin-eof']
  if (config.comPort) args.push('--port', config.comPort)
  else args.push('--no-serial')
  if (config.diagnostics) args.push('--diagnostics')
  if (config.gitWatchDir) args.push('--git-watch-dir', config.gitWatchDir)
  return args
}

function spawnKeyOf(config) {
  return [config.python, config.projectDir, config.comPort, config.diagnostics ? '1' : '0', config.gitWatchDir || ''].join('\u0000')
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
export function createBridgeService({ port = LISTEN_PORT, file = defaultConfigPath() } = {}) {
  let config = readConfig(file)
  let child = null
  let spawnKey = null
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
    }
  }

  function wire(proc) {
    const decoder = new StringDecoder('utf8')
    let buffer = ''
    const pump = chunk => {
      buffer += decoder.write(chunk)
      let index
      while ((index = buffer.indexOf('\n')) >= 0) {
        pushLog(buffer.slice(0, index))
        buffer = buffer.slice(index + 1)
      }
      if (buffer.length > 2000) {
        pushLog(buffer)
        buffer = ''
      }
    }
    proc.stdout.on('data', pump)
    proc.stderr.on('data', pump)
    proc.stdout.on('end', () => {
      buffer += decoder.end()
      if (buffer) {
        pushLog(buffer)
        buffer = ''
      }
    })
    if (proc.stdin) proc.stdin.on('error', () => {})
    proc.on('spawn', () => {
      if (child === proc) phase = 'running'
    })
    proc.on('error', error => {
      if (child !== proc) return
      child = null
      stopping = false
      phase = 'error'
      message = describeSpawnError(error, config.python)
      startedAt = null
    })
    proc.on('exit', (code, signal) => {
      if (child !== proc) return
      child = null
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
    if (disposed || child) return
    if (await probePort(port)) {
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
    spawnKey = spawnKeyOf(config)
    child = proc
    wire(proc)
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
      }, STOP_TIMEOUT_MS)
      proc.once('exit', finish)
      try {
        proc.kill()
      } catch {
        finish()
      }
      try {
        proc.stdin.end()
      } catch {}
    })
    if (child === proc) child = null
    stopping = false
    phase = 'off'
    message = null
    startedAt = null
  }

  async function state() {
    const listening = await probePort(port)
    return {
      config: { ...config },
      status: { ...status(), listening, external: listening && !child },
    }
  }

  async function save(patch) {
    const next = applyPatch(config, patch)
    writeConfig(next, file)
    const previous = config
    config = next
    if (next.enabled) {
      if (child && spawnKeyOf(previous) !== spawnKeyOf(next)) {
        await stop()
        await start()
      } else if (!child) {
        await start()
      }
    } else if (child || phase === 'starting') {
      await stop()
    }
    return await state()
  }

  async function restart() {
    if (!config.enabled) throw fail('桥接当前未启用，请先打开「启用」并保存')
    await stop()
    await start()
    return await state()
  }

  /** Port enumeration never rejects: the page renders the error inline. */
  async function ports() {
    try {
      return { ports: await scanPorts(config.python), error: null }
    } catch (error) {
      return { ports: [], error: String((error && error.message) || error) }
    }
  }

  async function startIfEnabled() {
    if (!config.enabled || disposed) return
    try {
      await start()
    } catch (error) {
      phase = 'error'
      message = String((error && error.message) || error)
      pushLog(`启动失败：${message}`)
    }
  }

  function dispose() {
    disposed = true
    void stop()
  }

  return {
    port,
    configPath: file,
    state,
    save,
    restart,
    ports,
    startIfEnabled,
    dispose,
    status,
    get config() {
      return { ...config }
    },
  }
}
