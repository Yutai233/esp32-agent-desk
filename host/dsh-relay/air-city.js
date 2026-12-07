// AQI city lookup belongs to the owner-only Settings surface, not the relay.
const ENDPOINT = 'https://geocoding-api.open-meteo.com/v1/search'
const RESULT_LIMIT = 8
const RESPONSE_LIMIT_BYTES = 128 * 1024
const QUERY_LIMIT = 80
const TIMEOUT_MS = 5000
const CITY_KEYS = ['id', 'name', 'admin', 'country', 'lat', 'lon']
const UNSAFE_TEXT = /[\p{Cc}\u202a-\u202e\u2066-\u2069]/u
const isObject = value => value !== null && typeof value === 'object' && !Array.isArray(value)

function cleanText(value, limit) {
  if (typeof value !== 'string' || value.length > limit || UNSAFE_TEXT.test(value)) return null
  return value.trim()
}

/** Return a private, allowlisted settings record; undefined means invalid (null means off). */
export function normalizeAirCity(value) {
  if (value === null) return null
  if (!isObject(value) || Object.keys(value).length !== CITY_KEYS.length
    || !CITY_KEYS.every(key => Object.hasOwn(value, key))) return undefined
  const { id, lat, lon } = value
  if (!Number.isSafeInteger(id) || id <= 0 || !Number.isFinite(lat) || Math.abs(lat) > 90
    || !Number.isFinite(lon) || Math.abs(lon) > 180) return undefined
  const name = cleanText(value.name, 128)
  const admin = cleanText(value.admin, 384)
  const country = cleanText(value.country, 128)
  if (!name || admin === null || country === null) return undefined
  return { id, name, admin, country, lat: lat === 0 ? 0 : lat, lon: lon === 0 ? 0 : lon }
}

function cityFromResult(row) {
  if (!isObject(row)) return undefined
  const name = cleanText(row.name, 128)
  const country = cleanText(row.country, 128) || cleanText(row.country_code, 2) || ''
  const admin = [...new Set([row.admin3, row.admin2, row.admin1]
    .map(value => cleanText(value, 120)).filter(value => value && value !== name && value !== country))].join(', ')
  return normalizeAirCity({ id: row.id, name, admin, country, lat: row.latitude, lon: row.longitude })
}

async function readJson(response) {
  const reader = response.body.getReader()
  const decoder = new TextDecoder('utf-8', { fatal: true })
  let size = 0
  let text = ''
  try {
    for (;;) {
      const { value, done } = await reader.read()
      if (done) break
      size += value.byteLength
      if (size > RESPONSE_LIMIT_BYTES) throw new Error('Geocoding response too large')
      text += decoder.decode(value, { stream: true })
    }
    return JSON.parse(text + decoder.decode())
  } finally {
    void reader.cancel().catch(() => {})
    reader.releaseLock()
  }
}

/** Search by explicitly submitted city text only. Never persist or log the query or raw provider response. */
export async function searchAirCities(payload, { fetchImpl = globalThis.fetch, signal, timeoutMs = TIMEOUT_MS } = {}) {
  const reply = (status, cities = []) => ({ status, cities })
  const query = cleanText(payload?.query, QUERY_LIMIT)
  if (!query || query.length < 2) return reply('invalid')
  const url = new URL(ENDPOINT)
  url.search = new URLSearchParams({ name: query, count: String(RESULT_LIMIT), language: payload.language === 'zh' ? 'zh' : 'en', format: 'json' })
  const timer = AbortSignal.timeout(timeoutMs)
  const requestSignal = signal ? AbortSignal.any([signal, timer]) : timer
  try {
    requestSignal.throwIfAborted()
    const response = await fetchImpl(url, { signal: requestSignal, redirect: 'error', headers: { Accept: 'application/json' } })
    if (!response.ok) {
      void response.body?.cancel().catch(() => {})
      return reply('error')
    }
    const data = await readJson(response)
    if (!isObject(data) || data.error || (Object.hasOwn(data, 'results') && !Array.isArray(data.results))) return reply('error')
    const cities = new Map()
    for (const candidate of (data.results ?? []).slice(0, RESULT_LIMIT)) {
      const city = cityFromResult(candidate)
      if (city && !cities.has(city.id)) cities.set(city.id, city)
    }
    return cities.size ? reply('ok', [...cities.values()]) : reply('empty')
  } catch {
    return reply(timer.aborted ? 'timeout' : 'error')
  }
}
