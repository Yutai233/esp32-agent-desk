"""Test public release discovery, bounded polling, and transport publication offline."""

import io
import json
import threading
import time
import unittest
from email.message import Message
from unittest.mock import MagicMock, Mock, patch
from urllib.error import HTTPError
from urllib.request import Request

from host import bridge
from host import firmware_release as fw
from host.transport import FrameSink, Publisher


def asset(tag, name):
    return {'name': name, 'size': 56, 'state': 'uploaded', 'browser_download_url': f'{fw.DOWNLOAD_ROOT}/{tag}/{name}'}


def release(tag, **fields):
    return {'tag_name': tag, 'draft': False, 'prerelease': False,
            'assets': [asset(tag, name) for name in (fw.BUNDLE_ASSET, fw.MANIFEST_ASSET)], **fields}


def manifest(tag, **fields):
    return {'schema': 1, 'version': tag, 'board': fw.BOARD, 'asset': fw.BUNDLE_ASSET, 'sha256': 'a' * 64, **fields}


NEXT_PAGE = '<https://invalid.example/never-follow-me>; rel="next"'


class GithubFixture:
    def __init__(self, *pages, manifests=None):
        self.pages = pages
        self.manifests = manifests or {}
        self.calls = []

    def __call__(self, url, limit, _deadline):
        self.calls.append(url)
        if url.startswith(f'{fw.RELEASES_URL}?per_page={fw.PER_PAGE}&page='):
            page = int(url.rsplit('=', 1)[-1])
            assert limit == fw.MAX_RELEASES_BYTES
            return self.pages[page - 1]
        tag, name = url.removeprefix(f'{fw.DOWNLOAD_ROOT}/').split('/')
        assert name == fw.MANIFEST_ASSET  # Never request the bundle or source ZIP.
        assert limit == fw.MAX_MANIFEST_BYTES
        value = self.manifests[tag]
        if isinstance(value, Exception):
            raise value
        return value, ''


class SelectionTests(unittest.TestCase):
    def test_selects_highest_numeric_tag_across_pages_and_fetches_only_its_manifest(self):
        source_only = release('v0.1.0', assets=[])
        wrong_url = asset('v8.0.0', fw.BUNDLE_ASSET)
        wrong_url['browser_download_url'] = 'https://elsewhere.example/esp32.zip'
        staged = asset('v7.0.0', fw.BUNDLE_ASSET)
        staged['state'] = 'starter'
        first = [release('v2.9.99'), source_only, release('v999.0.0', draft=True), release('v900.0.0', prerelease=True),
                 release('v2.99.99-rc1'), release('v3.0.0+meta'), release('v3.00.0'), release('v1000.1.0'),
                 release('v4.1.0\n'), release('v8.0.0', assets=[wrong_url, asset('v8.0.0', fw.MANIFEST_ASSET)]),
                 release('v7.0.0', assets=[staged, asset('v7.0.0', fw.MANIFEST_ASSET)])]
        api = GithubFixture((first, NEXT_PAGE), ([release('v2.10.0'), release('v2.9.100')], ''),
                            manifests={'v2.10.0': manifest('v2.10.0')})
        self.assertEqual(fw.find_release(api), 'v2.10.0')
        self.assertEqual(api.calls, [f'{fw.RELEASES_URL}?per_page={fw.PER_PAGE}&page=1',
                                     f'{fw.RELEASES_URL}?per_page={fw.PER_PAGE}&page=2',
                                     f'{fw.DOWNLOAD_ROOT}/v2.10.0/{fw.MANIFEST_ASSET}'])

    def test_skips_explicitly_incompatible_manifest(self):
        tags = ['v3.2.1', 'v2.0.0', 'v1.0.0']
        api = GithubFixture(([release(tag) for tag in tags], ''), manifests={
            tags[0]: manifest(tags[0], board='different-board'), tags[1]: {'schema': 2}, tags[2]: manifest(tags[2]),
        })
        self.assertEqual(fw.find_release(api), tags[2])

    def test_source_only_release_is_not_an_update(self):
        api = GithubFixture(([release('v0.1.0', assets=[])], ''))
        self.assertIsNone(fw.find_release(api))
        self.assertEqual(len(api.calls), 1)
        self.assertIsNone(fw.find_release(GithubFixture(([], ''))))

    def test_broken_higher_candidate_does_not_report_a_lower_release(self):
        top, lower = 'v3.0.0', 'v2.0.0'
        for bad in (TimeoutError(), HTTPError('', 404, '', Message(), io.BytesIO()), ValueError(), [], {},
                    manifest(top, schema=True), manifest(top, schema=-1), manifest(top, version=lower),
                    manifest(top, asset='bad.zip'), manifest(top, sha256='A' * 64)):
            with self.subTest(bad=bad):
                api = GithubFixture(([release(lower), release(top)], ''),
                                    manifests={top: bad, lower: manifest(lower)})
                try:
                    with self.assertRaises((ValueError, OSError)):
                        fw.find_release(api)
                finally:
                    if isinstance(bad, HTTPError):
                        bad.close()
                self.assertEqual(len(api.calls), 2)
                self.assertIn(f'/{top}/', api.calls[-1])

    def test_partial_listing_is_failure_not_none_or_best_so_far(self):
        api = GithubFixture(*[([release('v1.0.0')], NEXT_PAGE)] * fw.MAX_PAGES)
        with self.assertRaises(ValueError):
            fw.find_release(api)
        self.assertEqual(len(api.calls), fw.MAX_PAGES)
        for broken in ({'message': 'rate limited'}, [None], [release('v2.0.0', draft=0)],
                       [release('v2.0.0', assets=None)]):
            with self.subTest(broken=broken), self.assertRaises(ValueError):
                fw.find_release(GithubFixture((broken, '')))


class StubResponse(io.BytesIO):
    status = 200

    def __init__(self, body, **headers):
        super().__init__(body)
        self.headers = Message()
        for key, value in headers.items():
            self.headers[key] = value


class HttpTests(unittest.TestCase):
    def test_requests_are_authenticated_by_tls_only_and_bounded(self):
        opener = Mock()
        opener.open.return_value = StubResponse(b'[]', **{'Content-Length': '2'})
        with patch.object(fw, 'build_opener', return_value=opener) as factory:
            self.assertEqual(fw._get_json(f'{fw.RELEASES_URL}?page=1', 2, time.monotonic() + 1), ([], ''))
        self.assertEqual(factory.call_args.args[0].proxies, {})
        request, = opener.open.call_args.args
        self.assertEqual(request.get_method(), 'GET')
        self.assertEqual(request.get_header('Accept'), 'application/vnd.github+json')
        self.assertIsNone(request.get_header('Authorization'))
        self.assertLessEqual(opener.open.call_args.kwargs['timeout'], 1)
        self.assertTrue(opener.open.return_value.closed)

    def test_overlong_truncated_and_invalid_response_fails(self):
        cases = [(b'[1,2]', 4, {}), (b'[]', 2, {'Content-Length': '4'}),
                 (b'[]', 8, {'Content-Length': '4'}), (b'[]', 2, {'Content-Encoding': 'gzip'}),
                 (b'\xff', 3, {}), (b'{"x":0,"x":1}', 64, {}), (b'[NaN]', 64, {})]
        for body, limit, headers in cases:
            with self.subTest(body=body, headers=headers):
                opener = Mock(open=Mock(return_value=StubResponse(body, **headers)))
                with patch.object(fw, 'build_opener', return_value=opener), self.assertRaises(ValueError):
                    fw._get_json(f'{fw.RELEASES_URL}?page=1', limit, time.monotonic() + 5)
                self.assertTrue(opener.open.return_value.closed)

    def test_expired_deadline_never_opens_connection(self):
        opener = Mock()
        with patch.object(fw, 'build_opener', return_value=opener), self.assertRaises(TimeoutError):
            fw._get_json(f'{fw.RELEASES_URL}?page=1', 2, time.monotonic() - 1)
        opener.open.assert_not_called()

    def test_only_github_asset_storage_redirects_are_allowed_without_reading_bodies(self):
        handler = fw._AssetRedirects()
        parent = Mock()
        handler.add_parent(parent)
        source = f'{fw.DOWNLOAD_ROOT}/v2.0.0/{fw.MANIFEST_ASSET}'
        cdn_url = 'https://release-assets.githubusercontent.com/asset?token=signed'
        for url, target, allowed in (
            (source, cdn_url, True), (source, 'http://release-assets.githubusercontent.com/asset', False),
            (source, 'https://release-assets.githubusercontent.com@elsewhere.example/asset', False),
            (source, 'https://elsewhere.example/asset', False), (fw.RELEASES_URL, cdn_url, False),
        ):
            with self.subTest(url=url, target=target):
                parent.reset_mock()
                request, response, headers = Request(url), Mock(), Message()
                request.timeout = 2
                headers['Location'] = target
                if allowed:
                    handler.http_error_302(request, response, 302, '', headers)
                    redirected, = parent.open.call_args.args
                    self.assertEqual((redirected.full_url, redirected.get_method()), (target, 'GET'))
                else:
                    with self.assertRaises(ValueError):
                        handler.http_error_302(request, response, 302, '', headers)
                    parent.open.assert_not_called()
                response.read.assert_not_called()
                response.close.assert_called_once()


class PollTests(unittest.TestCase):
    def test_bridge_starts_background_poll_and_publishes_its_cached_snapshot(self):
        release_source = fw.ReleaseSource()
        sink = Mock()
        sink.ensure.side_effect = [True, KeyboardInterrupt]
        with patch.multiple(
            bridge, RelayServer=MagicMock(), make_sink=Mock(return_value=sink),
            WindowsSampler=Mock(return_value=Mock(sample=Mock(return_value={}))),
            HeadsetSource=Mock(return_value=None), find_nvidia_smi=Mock(return_value=None),
            ReleaseSource=Mock(return_value=release_source),
        ), patch.object(bridge.threading, 'Thread') as threads, patch.dict(
            bridge.os.environ, {bridge.TOKEN_ENV: 'test-token-123456', bridge.LHM_SENSOR_ENV: ''},
        ):
            self.assertEqual(bridge.main(['--no-serial']), 0)
        workers = [call.kwargs for call in threads.call_args_list if call.kwargs['name'] == 'fw-release']
        self.assertEqual(len(workers), 1)
        self.assertTrue(workers[0]['daemon'])
        self.assertEqual(workers[0]['target'], release_source.poll)
        self.assertTrue(workers[0]['args'][0].is_set())
        release_frames = [call.args[0] for call in sink.send.call_args_list if call.args[0]['t'] == 'fw.release']
        self.assertEqual(release_frames, [{'t': 'fw.release', 'status': 'checking', 'version': None, 'checked': None}])

    def test_success_and_none_are_cached_on_error_and_backoff_resets(self):
        events = iter(('v9.10.0', OSError('private'), ValueError('private'), None, TimeoutError()))
        frames, checks, delays = [], [], []
        times = iter((1_700_000_000, 1_700_100_000))

        def lookup():
            checks.append(source.sample())
            event = next(events)
            if isinstance(event, Exception):
                raise event
            return event

        source = fw.ReleaseSource(lookup, wall=lambda: next(times))

        class Stop:
            def is_set(self):
                return len(delays) == 5

            def wait(self, delay):
                delays.append(delay)
                frames.append(source.sample())

        source.poll(Stop())
        a, b = (time.strftime('%m-%d %H:%M', time.localtime(t)) for t in (1_700_000_000, 1_700_100_000))
        self.assertEqual(delays, [fw.POLL_INTERVAL, fw.RETRY_MIN, 2 * fw.RETRY_MIN, fw.POLL_INTERVAL, fw.RETRY_MIN])
        self.assertEqual([(f['status'], f['version'], f['checked']) for f in frames],
                         [('ok', 'v9.10.0', a), ('error', 'v9.10.0', a), ('error', 'v9.10.0', a),
                          ('none', None, b), ('error', None, b)])
        self.assertEqual([(f['status'], f['version'], f['checked']) for f in checks],
                         [('checking', None, None), ('checking', 'v9.10.0', a), ('checking', 'v9.10.0', a),
                          ('checking', 'v9.10.0', a), ('checking', None, b)])

    def test_stalled_network_reports_error_without_blocking_transport_or_spawning_more_requests(self):
        entered, release, returned = threading.Event(), threading.Event(), threading.Event()
        calls, writes = [], []

        def lookup():
            calls.append(1)
            entered.set()
            try:
                release.wait(5)
                return 'v1.0.0'
            finally:
                returned.set()

        source = fw.ReleaseSource(lookup, timeout=0.05)
        publisher = Publisher(FrameSink(Mock(ensure=Mock(return_value=True), send=lambda data: writes.append(data) or True)),
                              release_sample=source.sample)
        delays = []

        class Stop:
            def is_set(self):
                return len(delays) == 9

            def wait(self, delay):
                delays.append(delay)

        worker = threading.Thread(target=source.poll, args=(Stop(),), daemon=True)
        worker.start()
        try:
            self.assertTrue(entered.wait(1))
            publisher.tick(0, None)
            self.assertEqual(json.loads(writes[-1])['t'], 'fw.release')
            worker.join(1)
            self.assertFalse(worker.is_alive())
            self.assertEqual(calls, [1])
            self.assertEqual(delays, [60, 120, 240, 480, 960, 1920, 3600, 3600, 3600])
            publisher.tick(0.1, None)
            self.assertEqual(json.loads(writes[-1]), {'t': 'fw.release', 'status': 'error', 'version': None, 'checked': None})
        finally:
            release.set()
        self.assertTrue(returned.wait(1))
        self.assertEqual(source.sample()['status'], 'error')

    def test_publishes_on_change_heartbeat_and_reconnect_independently_of_fw_build(self):
        frames = []
        state = {'t': 'fw.release', 'status': 'checking', 'version': None, 'checked': None}
        sink = Mock(ensure=Mock(return_value=True), send=lambda frame: frames.append(frame) or True)
        publisher = Publisher(sink, firmware_sample=lambda: {'t': 'fw.build'}, release_sample=lambda: state)
        publisher.tick(0, None)
        self.assertEqual([f['t'] for f in frames], ['ping', 'fw.build', 'fw.release'])
        publisher.tick(0.1, None)
        self.assertEqual(len(frames), 3)
        state = {'t': 'fw.release', 'status': 'ok', 'version': 'v9.10.0', 'checked': '12-01 19:55'}
        publisher.tick(0.2, None)
        self.assertEqual(frames[-1], state)
        publisher.tick(2, None)
        self.assertEqual([f['t'] for f in frames[-2:]], ['ping', 'fw.build'])
        publisher.tick(2.2, None)
        self.assertEqual(frames[-1], state)
        sink.ensure.return_value = False
        publisher.tick(2.3, None)
        sink.ensure.return_value = True
        publisher.tick(2.4, None)
        self.assertEqual([f['t'] for f in frames[-3:]], ['ping', 'fw.build', 'fw.release'])
        self.assertEqual(frames[-1], state)


if __name__ == '__main__':
    unittest.main()
