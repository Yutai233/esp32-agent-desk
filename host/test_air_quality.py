"""Offline tests for the city-local forecast, cache, and USB/BLE wire path."""

from contextlib import redirect_stderr
import datetime as dt
from decimal import Decimal
from io import BytesIO, StringIO
import json
import threading
import unittest
from unittest.mock import Mock, patch
from urllib.parse import parse_qs, urlsplit
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

from host.air_quality import (
    EMPTY_ROW, HOST, HTTP_TIMEOUT, MAX_RESPONSE, POLL_INTERVAL, RETRY_MAX, RETRY_MIN,
    VALID_SECONDS, AirQualitySource, fetch_forecast, forecast_rows,
)
from host.ble_transport import BleLink
from host.bridge import main
from host.transport import AIR_INTERVAL, FrameSink, Publisher, SerialLink


def epoch(year, month, day, hour=0, *, offset=0):
    return int(dt.datetime(year, month, day, hour,
                           tzinfo=dt.timezone(dt.timedelta(hours=offset))).timestamp())


def payload(hours, aqi=None, pm=None, zone='Asia/Shanghai'):
    return {'timezone': zone, 'hourly': {'time': hours, 'us_aqi': aqi, 'pm2_5': pm}}


TODAY = epoch(2026, 12, 1, offset=8)
TOMORROW = TODAY + 86400
HOURS = list(range(TODAY, TOMORROW, 3600))


class ForecastTests(unittest.TestCase):
    def test_group_by_selected_city_and_never_relabel_yesterday(self):
        data = payload([TODAY - 3600, *HOURS, TOMORROW, TOMORROW + 3600, TOMORROW + 86400],
                       [800, *range(24), 1500, -6, 800],
                       [990, *([Decimal('35.47')] * 24), 4, None, 990])
        at = TODAY + 1.25  # Selected city already crossed midnight; UTC has not.
        self.assertEqual(forecast_rows(data, at), (((23, 354, 2), (999, 40, None)), TODAY, TOMORROW))
        stale = payload([TODAY - 3600], [400], [200])
        self.assertEqual(forecast_rows(stale, at)[0], (EMPTY_ROW, EMPTY_ROW))

    def test_epa_bands_and_decimal_truncation(self):
        for concentration, band, tenths in (
            ('0', 1, 0), ('9.09', 1, 90), ('9.1', 2, 91), ('35.49', 2, 354),
            ('35.5', 3, 355), ('55.49', 3, 554), ('55.5', 4, 555),
            ('125.49', 4, 1254), ('125.5', 5, 1255), ('225.49', 5, 2254),
            ('225.5', 6, 2255), ('999', 6, 9990),
        ):
            with self.subTest(concentration=concentration):
                data = payload(HOURS, pm=[Decimal(concentration)] * 24)
                self.assertEqual(forecast_rows(data, TODAY)[0][0], (None, tenths, band))
        data = payload(HOURS, pm=[Decimal('9.0'), Decimal('9.2')] * 12)
        self.assertEqual(forecast_rows(data, TODAY)[0][0], (None, 91, 2))

    def test_missing_invalid_and_duplicate_hours_do_not_skew_daily_rows(self):
        data = payload([*HOURS, TODAY, TOMORROW, True],
                       [True, '54', -1, 0, float('inf')],
                       [None, -2, True, 999.1, float('nan'), *([Decimal('12.29')] * 19), 900, 1, 1])
        self.assertEqual(forecast_rows(data, TODAY)[0], ((0, 122, 2), (None, 10, None)))
        data = payload(HOURS, [Decimal('NaN')], [None] * 7 + [10] * 17)
        self.assertEqual(forecast_rows(data, TODAY)[0][0], (None, 100, None))
        data['hourly']['pm2_5'].append(200)
        self.assertEqual(forecast_rows(data, TODAY)[0][0], (None, 100, None))
        for data in (None, {'timezone': '../bad', 'hourly': {'time': []}}, payload(None)):
            with self.subTest(data=data), self.assertRaises(ValueError):
                forecast_rows(data, TODAY)

    def test_real_day_length_on_both_dst_transitions(self):
        try:
            ZoneInfo('America/New_York')
        except ZoneInfoNotFoundError:
            self.skipTest('requires host IANA timezone data or tzdata')
        for start, end, expected_hours in (
            (epoch(2026, 3, 8, offset=-5), epoch(2026, 3, 9, offset=-4), 23),
            (epoch(2026, 11, 1, offset=-4), epoch(2026, 11, 2, offset=-5), 25),
        ):
            with self.subTest(hours=expected_hours):
                hours = list(range(start, end, 3600))
                aqi = [998, *range(expected_hours), 80]
                data = payload([start - 3600, *hours, end], aqi,
                               [990, *([10] * expected_hours), 1], 'America/New_York')
                data['utc_offset_seconds'] = -18000  # Single response offset is not enough.
                expected = ((expected_hours - 1, 100, 2), (80, 10, None))
                self.assertEqual(forecast_rows(data, end - 0.5), (expected, start, end))
                # At midnight, yesterday's values must never be relabeled today.
                self.assertEqual(forecast_rows(data, end)[0][0], (80, 10, None))

    @patch('host.air_quality.ZoneInfo', side_effect=ZoneInfoNotFoundError('missing'))
    def test_missing_windows_tzdata_does_not_guess_dst(self, _zone):
        self.assertEqual(forecast_rows(payload(HOURS, [1]), TODAY)[0][0], (1, None, None))
        with self.assertRaisesRegex(ValueError, 'timezone data unavailable'):
            forecast_rows(payload(HOURS, [1], zone='America/New_York'), TODAY)


class Response(BytesIO):
    status = 200

    def __init__(self, body, **headers):
        super().__init__(body)
        self.headers = headers


class FetchTests(unittest.TestCase):
    @patch('host.air_quality.http.client.HTTPSConnection')
    def test_fetch_is_fixed_https_and_only_sends_coordinates_and_provider_params(self, connection):
        response = Response(b'{"sample":9.19}')
        conn = connection.return_value
        conn.getresponse.return_value = response
        self.assertEqual(fetch_forecast(32.05, 118.8), {'sample': Decimal('9.19')})
        connection.assert_called_once_with(HOST, timeout=HTTP_TIMEOUT)
        method, path = conn.request.call_args.args
        self.assertEqual(method, 'GET')
        self.assertEqual(urlsplit(path).path, '/v1/air-quality')
        self.assertEqual(parse_qs(urlsplit(path).query), {
            'latitude': ['32.05'], 'longitude': ['118.8'], 'hourly': ['us_aqi,pm2_5'],
            'timezone': ['auto'], 'timeformat': ['unixtime'], 'past_days': ['1'], 'forecast_days': ['3'],
        })
        self.assertEqual(conn.request.call_args.kwargs, {'headers': {'Accept': 'application/json'}})
        self.assertTrue(response.closed)
        conn.close.assert_called_once()

    @patch('host.air_quality.http.client.HTTPSConnection')
    def test_http_error_compression_and_oversize_are_rejected(self, connection):
        redirect = Response(b'', Location='https://example.invalid/')
        redirect.status = 302
        for response in (redirect, Response(b'x' * (MAX_RESPONSE + 1)),
                         Response(b'{}', **{'Content-Length': '999999'}),
                         Response(b'{}', **{'Content-Length': '3'}),
                         Response(b'{}', **{'Content-Encoding': 'gzip'})):
            with self.subTest(status=response.status, headers=response.headers), self.assertRaises(ValueError):
                connection.return_value.getresponse.return_value = response
                fetch_forecast(0, 0)
            self.assertTrue(response.closed)
        self.assertEqual(connection.call_count, 5)


class Clock:
    def __init__(self, now):
        self.now = now

    def __call__(self):
        return self.now


class PollStop:
    """Run deterministic poll attempts without waiting through real backoff."""

    def __init__(self, cycles):
        self.cycles = cycles
        self.delays = []

    def is_set(self):
        return self.cycles == len(self.delays)

    def wait(self, delay):
        self.delays.append(delay)


class CacheTests(unittest.TestCase):
    def setUp(self):
        self.clock, self.wall = Clock(100), Clock(TODAY + 10)
        self.fetch = Mock(return_value=payload(HOURS, [16] * 24, [1] * 24))
        self.source = AirQualitySource(0, 0, fetch=self.fetch, monotonic=self.clock, wall=self.wall)

    def test_no_city_clear_and_selected_outage_are_distinct(self):
        disabled = AirQualitySource(fetch=self.fetch)
        disabled.poll(PollStop(1))
        self.fetch.assert_not_called()
        self.assertEqual(disabled.sample()['aq'], {'selected': False, 'ttl': 0, 'today': EMPTY_ROW,
                                                    'tomorrow': EMPTY_ROW})
        self.fetch.side_effect = OSError('private upstream request')
        stop = PollStop(3)
        self.source.poll(stop)
        self.assertEqual(stop.delays, [RETRY_MIN, RETRY_MIN * 2, RETRY_MIN * 4])
        self.assertEqual(self.source.sample()['aq'], dict(disabled.sample()['aq'], selected=True))

    def test_free_running_worker_never_blocks_snapshot_or_accumulates_requests(self):
        started, finished, release = (threading.Event() for _ in range(3))

        def fetch(*_):
            started.set()
            try:
                release.wait(3)
                return payload(HOURS, [70])
            finally:
                finished.set()

        self.fetch.side_effect = fetch
        self.source._timeout = 0.02
        stop = PollStop(4)
        thread = threading.Thread(target=self.source.poll, args=(stop,), daemon=True)
        thread.start()
        try:
            self.assertTrue(started.wait(2))
            self.assertEqual(self.source.sample()['aq']['ttl'], 0)
            thread.join(2)
            self.assertFalse(thread.is_alive())
            self.fetch.assert_called_once_with(0, 0)
            self.assertEqual(stop.delays, [RETRY_MIN, 2 * RETRY_MIN, 4 * RETRY_MIN, RETRY_MAX])
        finally:
            release.set()
            finished.wait(2)
        self.assertEqual(self.source.sample()['aq']['ttl'], 0)

    def test_monotonic_validity_cannot_be_extended_by_retry_or_clock_adjustment(self):
        stop = PollStop(1)
        self.source.poll(stop)
        self.assertEqual(stop.delays, [POLL_INTERVAL])
        self.assertEqual(self.source.sample()['aq']['ttl'], VALID_SECONDS)
        self.clock.now += 90.2
        self.wall.now += 1  # Monotonic deadline remains effective after a clock setback.
        self.fetch.side_effect = OSError()
        self.source.poll(PollStop(1))
        self.assertEqual(self.source.sample()['aq']['ttl'], VALID_SECONDS - 91)
        self.clock.now = 100 + VALID_SECONDS
        self.assertEqual(self.source.sample()['aq']['today'], EMPTY_ROW)
        self.wall.now = TODAY - 1
        self.clock.now = 100
        self.assertEqual(self.source.sample()['aq']['ttl'], 0)

    def test_midnight_floor_and_wall_clock_suspend(self):
        self.wall.now = TOMORROW - 45.25
        stop = PollStop(1)
        self.source.poll(stop)
        self.assertEqual(stop.delays, [45.25])
        self.assertEqual(self.source.sample()['aq']['ttl'], 45)
        self.assertEqual(self.source.sample(5)['aq']['ttl'], 40)
        self.wall.now = TOMORROW - 0.25
        self.assertEqual(self.source.sample()['aq']['ttl'], 0)
        self.wall.now = TOMORROW  # A wall-only jump still clears on rollover.
        self.assertEqual(self.source.sample()['aq']['today'], EMPTY_ROW)

    def test_old_or_empty_response_has_zero_ttl_even_with_city(self):
        self.wall.now = TOMORROW
        self.source.poll(PollStop(1))
        self.assertTrue(self.source.sample()['aq']['selected'])
        self.assertEqual(self.source.sample()['aq']['ttl'], 0)
        self.assertEqual(self.source.sample()['aq']['today'], EMPTY_ROW)


class PublisherTests(unittest.TestCase):
    def test_clear_reconnect_and_shared_line_transport(self):
        for name, timeout in (('usb', SerialLink.write_timeout), ('ble', BleLink.write_timeout)):
            with self.subTest(transport=name):
                link = Mock(write_timeout=timeout)
                link.ensure.return_value = True
                link.send.return_value = True
                clock, wall = Clock(100), Clock(TODAY)
                source = AirQualitySource(32, 118, wall=wall, monotonic=clock,
                                          fetch=lambda *_: payload(HOURS, [12] * 24, [4] * 24))
                publisher = Publisher(FrameSink(link), air_sample=source.sample)

                def tick(seconds):
                    clock.now, wall.now = 100 + seconds, TODAY + seconds
                    publisher.tick(clock.now, None)

                def air_lines():
                    return [call.args[0] for call in link.send.call_args_list
                            if call.args[0].startswith(b'{"t":"air.quality"')]

                tick(0)
                self.assertEqual(json.loads(air_lines()[-1])['aq']['today'], [None, None, None])
                source.poll(PollStop(1))
                tick(1)
                tick(2)
                self.assertEqual(len(air_lines()), 2)
                self.assertEqual(json.loads(air_lines()[-1])['aq']['ttl'], VALID_SECONDS - 1 - timeout)
                tick(1 + AIR_INTERVAL)
                self.assertEqual(len(air_lines()), 3)
                self.assertEqual(json.loads(air_lines()[-1])['aq']['ttl'], VALID_SECONDS - 1 - AIR_INTERVAL - timeout)
                link.ensure.return_value = False
                tick(70)
                link.ensure.return_value = True
                tick(71)
                self.assertEqual(len(air_lines()), 4)
                self.assertEqual(json.loads(air_lines()[-1])['aq']['ttl'], VALID_SECONDS - 71 - timeout)
                tick(VALID_SECONDS)
                self.assertEqual(json.loads(air_lines()[-1])['aq'], {
                    'selected': True, 'ttl': 0, 'today': [None] * 3, 'tomorrow': [None] * 3,
                })
                none = Publisher(FrameSink(link), air_sample=AirQualitySource().sample)
                none.tick(clock.now, None)
                self.assertEqual(air_lines()[-1], b'{"t":"air.quality","aq":{"selected":false,"ttl":0,'
                                                  b'"today":[null,null,null],"tomorrow":[null,null,null]}}\n')

    def test_bridge_rejects_invalid_coordinates_before_binding(self):
        for args in (['--air-lat', '32'], ['--air-lon', '118'], ['--air-lat', 'NaN', '--air-lon', '10'],
                     ['--air-lat', '32', '--air-lon', 'inf'], ['--air-lat', '91', '--air-lon', '0'],
                     ['--air-lat', '0', '--air-lon', '-181'], ['--air-lat', 'private-text', '--air-lon', '10']):
            err = StringIO()
            with self.subTest(args=args), redirect_stderr(err), patch('host.bridge.RelayServer') as relay:
                with self.assertRaises(SystemExit) as captured:
                    main(['--no-serial', *args])
                self.assertEqual(captured.exception.code, 2)
                self.assertNotIn('private-text', err.getvalue())
                relay.assert_not_called()


if __name__ == '__main__':
    unittest.main()
