"""Publish modeled Open-Meteo forecasts, not station observations."""

from __future__ import annotations

import datetime as dt
from decimal import Decimal, DecimalException
import http.client
import json
import math
import re
import threading
import time
from dataclasses import dataclass
from urllib.parse import urlencode
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

HOST = 'air-quality-api.open-meteo.com'
PATH = '/v1/air-quality'
HTTP_TIMEOUT = 5
CHECK_TIMEOUT = 12
MAX_RESPONSE = 32 * 1024
POLL_INTERVAL = 30 * 60
VALID_SECONDS = 60 * 60
RETRY_MIN = 2 * 60
RETRY_MAX = 15 * 60
EMPTY_ROW = (None, None, None)
PM_MAX = Decimal('999')
# EPA's 2024-revised 24-hour PM2.5 breakpoints, inclusive upper bounds in tenths.
# https://aqs.epa.gov/aqsweb/documents/codetables/aqi_breakpoints.html
PM_BAND_MAX = (90, 354, 554, 1254, 2254)
_FETCH_ERRORS = (OSError, ValueError, RecursionError, DecimalException, http.client.HTTPException)
_ZONE_NAME = re.compile(r'[A-Za-z0-9_+-]+(?:/[A-Za-z0-9_+-]+)*', re.ASCII)


def _coordinates(lat, lon):
    return all(type(x) in (int, float) and -limit <= x <= limit
               for x, limit in ((lat, 90), (lon, 180)))


def fetch_forecast(lat, lon):
    if not _coordinates(lat, lon):
        raise ValueError('invalid air quality coordinates')
    # Open-Meteo can use a single UTC offset for the returned time range. Request
    # buffer hours on both sides and group the Unix hours using the true IANA zone.
    query = urlencode({'latitude': lat, 'longitude': lon, 'hourly': 'us_aqi,pm2_5',
                       'timezone': 'auto', 'timeformat': 'unixtime', 'past_days': 1,
                       'forecast_days': 3})
    deadline = time.monotonic() + CHECK_TIMEOUT
    # Direct TLS to the fixed host: this client neither follows redirects nor
    # uses environment proxy settings or adds any user identity/credentials.
    conn = http.client.HTTPSConnection(HOST, timeout=HTTP_TIMEOUT)
    try:
        conn.request('GET', PATH + '?' + query, headers={'Accept': 'application/json'})
        with conn.getresponse() as response:
            if response.status != 200 or response.headers.get('Content-Encoding', 'identity') != 'identity':
                raise ValueError('unexpected air quality response')
            length = response.headers.get('Content-Length')
            if length is not None:
                if re.fullmatch(r'[0-9]{1,9}', length) is None or int(length) > MAX_RESPONSE:
                    raise ValueError('oversized air quality response')
            body = bytearray()
            while len(body) <= MAX_RESPONSE:
                if time.monotonic() >= deadline:
                    raise TimeoutError('air quality request timed out')
                block = response.read1(min(4096, MAX_RESPONSE + 1 - len(body)))
                if not block:
                    break
                body.extend(block)
            if time.monotonic() >= deadline:
                raise TimeoutError('air quality request timed out')
            if len(body) > MAX_RESPONSE or (length is not None and len(body) != int(length)):
                raise ValueError('overlong or truncated air quality response')
            # Keep base-10 PM values exact: a float mean near an EPA breakpoint
            # could otherwise truncate to the wrong tenth.
            return json.loads(body.decode('utf-8'), parse_float=Decimal)
    finally:
        conn.close()


def _timezone(data):
    name = data.get('timezone')
    if not isinstance(name, str) or len(name) > 80 or _ZONE_NAME.fullmatch(name) is None:
        raise ValueError('invalid air quality timezone')
    try:
        return ZoneInfo(name)
    except ZoneInfoNotFoundError:
        # A Python on Windows without tzdata can still interpret these known
        # fixed zones for present-day forecasts. Never approximate a DST zone
        # with the provider's current UTC offset.
        if name == 'Asia/Shanghai':
            return dt.timezone(dt.timedelta(hours=8))
        if name in ('GMT', 'UTC', 'Etc/GMT', 'Etc/UTC'):
            return dt.timezone.utc
        raise ValueError('air quality timezone data unavailable') from None


def _number(value):
    if type(value) is int:
        return Decimal(value) if value >= 0 else None
    if type(value) is float and math.isfinite(value):
        value = Decimal(str(value))
    if type(value) is Decimal and value.is_finite() and value >= 0:
        return value
    return None


def _daily_row(aqi, pm25, expected_hours):
    aqi_max = max(aqi, default=None)
    if not pm25:
        return (aqi_max, None, None)
    # Truncate the mean to tenths before classifying. With sparse coverage show
    # the available-hour mean, but don't present it as an EPA 24-hour band.
    pm_tenths = int(sum(pm25) * 10 / len(pm25))
    band = None
    if len(pm25) >= math.ceil(expected_hours * 0.75):
        band = 1 + sum(pm_tenths > limit for limit in PM_BAND_MAX)
    return (aqi_max, pm_tenths, band)


def _day_start(day, zone):
    return dt.datetime.combine(day, dt.time.min, tzinfo=zone).timestamp()


def forecast_rows(data, now_wall):
    """Return today/tomorrow rows and the actual UTC bounds of local today."""
    if not isinstance(data, dict) or not isinstance(hourly := data.get('hourly'), dict):
        raise ValueError('invalid hourly air quality response')
    zone = _timezone(data)
    day = dt.datetime.fromtimestamp(now_wall, zone).date()
    day_bounds = [_day_start(day + dt.timedelta(days=i), zone) for i in range(3)]
    hours = hourly.get('time')
    if not isinstance(hours, list) or len(hours) > 120:
        raise ValueError('invalid air quality timestamps')
    us_aqi = hourly.get('us_aqi')
    pm2_5 = hourly.get('pm2_5')
    us_aqi = us_aqi if isinstance(us_aqi, list) else []
    pm2_5 = pm2_5 if isinstance(pm2_5, list) else []
    aqis = ([], [])
    pms = ([], [])
    seen = set()
    for i, hour in enumerate(hours):
        if type(hour) is not int or not day_bounds[0] <= hour < day_bounds[2] or hour in seen:
            continue
        seen.add(hour)
        # Epoch boundaries correctly retain both occurrences of repeated local
        # hours on fall-back days and don't assume that every day has 24 hours.
        index = int(hour >= day_bounds[1])
        aqi = _number(us_aqi[i]) if i < len(us_aqi) else None
        if aqi is not None:
            # Provider US AQI is the estimated composite of multiple pollutants;
            # daily max of those hourly values isn't the day's PM mean band.
            aqis[index].append(int(min(999, aqi)))
        pm = _number(pm2_5[i]) if i < len(pm2_5) else None
        if pm is not None and pm <= PM_MAX:
            pms[index].append(pm)
    rows = tuple(_daily_row(aqis[i], pms[i], (day_bounds[i + 1] - day_bounds[i]) / 3600)
                 for i in range(2))
    return rows, day_bounds[0], day_bounds[1]


def _frame(selected, ttl=0, today=EMPTY_ROW, tomorrow=EMPTY_ROW):
    return {'t': 'air.quality', 'aq': {'selected': selected, 'ttl': ttl,
                                      'today': today, 'tomorrow': tomorrow}}


@dataclass(frozen=True)
class _Forecast:
    rows: tuple
    day_start: float
    wall_expires: float
    mono_expires: float


class AirQualitySource:
    """One bounded forecast worker; publisher reads just an immutable cache."""

    def __init__(self, lat=None, lon=None, *, fetch=fetch_forecast, wall=time.time,
                 monotonic=time.monotonic, timeout=CHECK_TIMEOUT):
        self.selected = lat is not None or lon is not None
        if self.selected and not _coordinates(lat, lon):
            raise ValueError('air quality needs valid latitude and longitude')
        self._lat, self._lon = lat, lon
        self._fetch = fetch
        self._wall = wall
        self._monotonic = monotonic
        self._timeout = timeout
        self._forecast = None

    def _check(self, done, result):
        try:
            data = self._fetch(self._lat, self._lon)
            wall, monotonic = self._wall(), self._monotonic()
            rows, start, midnight = forecast_rows(data, wall)
            if any(row != EMPTY_ROW for row in rows):
                validity = min(VALID_SECONDS, midnight - wall)
                if validity > 0:
                    result.append((_Forecast(rows, start, wall + validity, monotonic + validity),
                                   monotonic + midnight - wall))
        except _FETCH_ERRORS:
            pass  # May contain URL, coordinates or connection details; not logged.
        finally:
            done.set()

    def poll(self, stop):
        if not self.selected:
            return
        retry = RETRY_MIN
        pending = None
        midnight = None
        while not stop.is_set():
            result = []
            completed = False
            if pending is None or pending.is_set():
                pending = threading.Event()
                threading.Thread(target=self._check, args=(pending, result), name='air-quality-http',
                                 daemon=True).start()
                completed = pending.wait(self._timeout)
            if stop.is_set():
                return
            now = self._monotonic()
            if completed and result:
                self._forecast, midnight = result[0]
                delay, retry = POLL_INTERVAL, RETRY_MIN
            else:
                # DNS/OS calls may outlive socket timeouts. Ignore any late
                # result and don't launch a second request until it has exited.
                delay, retry = retry, min(retry * 2, RETRY_MAX)
            if midnight is not None and now < midnight:
                delay = min(delay, max(1.0, midnight - now))
            stop.wait(delay)

    def sample(self, write_reserve=0):
        forecast = self._forecast
        if forecast is not None:
            wall = self._wall()
            if forecast.day_start <= wall:
                # Count down to absolute deadlines so a repeat/reconnect cannot
                # renew an old cache. Reserve time for the wire write because
                # firmware starts its relative timer only once the frame arrives.
                ttl = math.floor(min(VALID_SECONDS, forecast.wall_expires - wall,
                                     forecast.mono_expires - self._monotonic()) - write_reserve)
                if ttl > 0:
                    return _frame(True, ttl, *forecast.rows)
        return _frame(self.selected)
