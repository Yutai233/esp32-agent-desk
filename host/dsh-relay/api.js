/**
 * Client-facing RPC for the ESP32 Agent Desk bridge settings page.
 *
 * The settings page is a browser half, so its only channel to the plugin is the
 * connection RPC. Every operation is a POST under `/api/agent-buddy/`, admitted
 * for the owner peer only and wrapped in DSH's client-request/server-response
 * envelope (the same contract the bundled daily-report plugin uses).
 */
const API = 'agent-buddy/'
const METHODS = ['state', 'save', 'restart', 'ports', 'ble-devices', 'air-cities']

const isObject = value => value !== null && typeof value === 'object' && !Array.isArray(value)

function isUserPeer(peer) {
  return peer?.principal?.kind === 'owner' && !peer.signal?.aborted
}

async function dispatch(service, method, payload) {
  switch (method) {
    case 'state':
      return service.state()
    case 'save':
      return service.save(payload)
    case 'restart':
      return service.restart()
    case 'ports':
      return service.ports()
    case 'ble-devices':
      return service.bleDevices(payload)
    default:
      throw Object.assign(new Error(`unknown method: ${method}`), { code: 'unknown-method' })
  }
}

function makeHandler(connection, service, method) {
  return async request => {
    const admission = connection.admit(request)
    if ('rejection' in admission) return new Response('unauthorized', { status: admission.rejection })
    if (!isUserPeer(admission.peer)) return new Response('forbidden', { status: 403 })

    let message
    try {
      message = await request.json()
    } catch {
      return new Response('Invalid JSON.', { status: 400 })
    }
    if (!isObject(message) || message.type !== 'client-request' || typeof message.rpcId !== 'string') {
      return new Response('Invalid RPC envelope.', { status: 400 })
    }
    let payload = message.payload
    if (isObject(payload) && Object.keys(payload).length === 1 && isObject(payload.args)) payload = payload.args

    // Admission can expire while reading the body. The city route is the only
    // operation here that sends owner-submitted content beyond this host.
    if (!isUserPeer(admission.peer)) return new Response('forbidden', { status: 403 })
    const args = isObject(payload) ? payload : {}
    if (method === 'air-cities') {
      let value
      try {
        value = await service.airCities(args, request.signal, admission.peer.signal)
      } catch {
        value = { status: 'error', cities: [] }
      }
      if (!isUserPeer(admission.peer)) return new Response('forbidden', { status: 403 })
      return Response.json({ type: 'server-response', rpcId: message.rpcId, result: { ok: true, value } }, {
        headers: { 'Cache-Control': 'no-store' },
      })
    }

    let result
    try {
      result = { ok: true, value: await dispatch(service, method, args) }
    } catch (error) {
      result = {
        ok: false,
        error: {
          code: `${API}${(error && error.code) || 'failed'}`,
          message: String((error && error.message) || error),
          details: {},
        },
      }
    }
    return Response.json({ type: 'server-response', rpcId: message.rpcId, result }, {
      headers: { 'Cache-Control': 'no-store' },
    })
  }
}

/**
 * Register the bridge routes on the plugin scope. Returns false when this
 * deployment has no connection service (e.g. a headless host), so the relay half
 * keeps working without the settings page.
 */
export function installBridgeApi(scope, service) {
  const connection = scope.get('connection')
  if (!connection || typeof connection.admit !== 'function'
    || !connection.fetch || typeof connection.fetch.register !== 'function') {
    return false
  }
  const removers = METHODS.map(method => connection.fetch.register({
    path: `/api/${API}${method}`,
    methods: ['POST'],
    requestBody: 'buffered',
    fetch: makeHandler(connection, service, method),
  }))
  scope.effect(() => () => {
    for (const remove of removers.splice(0)) {
      try {
        remove()
      } catch {}
    }
  }, 'close ESP32 Agent Desk bridge API')
  return true
}
