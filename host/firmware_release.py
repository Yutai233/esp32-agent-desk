"""Read-only, unauthenticated discovery of public firmware releases."""

from __future__ import annotations

import http.client
import json
import re
import threading
import time
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

REPOSITORY = 'Yutai233/esp32-agent-desk'
RELEASES_URL = f'https://api.github.com/repos/{REPOSITORY}/releases'
DOWNLOAD_ROOT = f'https://github.com/{REPOSITORY}/releases/download'
BOARD = 'waveshare-esp32-s3-touch-amoled-2.16'
BUNDLE_ASSET = 'esp32-agent-desk-waveshare-2.16.zip'
MANIFEST_ASSET = 'firmware-manifest.json'
PER_PAGE = 50
MAX_PAGES = 5
MAX_RELEASES_BYTES = 2 * 1024 * 1024
MAX_MANIFEST_BYTES = 16 * 1024
HTTP_TIMEOUT = 5.0
CHECK_TIMEOUT = 25.0
POLL_INTERVAL = 6 * 60 * 60
RETRY_MIN = 60
RETRY_MAX = 60 * 60

_VERSION = re.compile(r'v(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})')
_SHA256 = re.compile(r'[0-9a-f]{64}')
_NEXT_LINK = re.compile(r';\s*rel="next"(?:\s*[,;]|\s*$)')
_ASSET_CDN = {'release-assets.githubusercontent.com', 'objects.githubusercontent.com'}
_CHECK_ERRORS = (OSError, ValueError, RecursionError, http.client.HTTPException)


def _release_frame(status, version=None, checked=None):
    return {'t': 'fw.release', 'status': status, 'version': version, 'checked': checked}


class _AssetRedirects(HTTPRedirectHandler):
    max_redirections = 2

    def http_error_302(self, req, fp, code, msg, headers):
        # Don't drain redirect bodies (urllib's default handler reads them
        # without a byte limit). Only the manifest may follow GitHub CDN redirects.
        try:
            newurl = headers.get('Location', '')
            target = urlsplit(newurl)
            from_asset = req.full_url.startswith(DOWNLOAD_ROOT + '/') or req.host in _ASSET_CDN
            if (not from_asset or target.scheme != 'https' or target.netloc not in _ASSET_CDN
                    or getattr(req, '_asset_redirects', 0) >= self.max_redirections):
                raise ValueError('unexpected release redirect')
            redirect = self.redirect_request(req, fp, code, msg, headers, newurl)
            redirect._asset_redirects = getattr(req, '_asset_redirects', 0) + 1
        finally:
            fp.close()
        return self.parent.open(redirect, timeout=req.timeout)

    http_error_301 = http_error_303 = http_error_307 = http_error_308 = http_error_302


def _unique_keys(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError('duplicate JSON key')
    return result


def _invalid_constant(_text):
    raise ValueError('invalid JSON constant')


def _remaining(deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError('release check timed out')
    return remaining


def _get_json(url, limit, deadline):
    # Don't pick up proxy credentials or add GitHub auth from the local host.
    opener = build_opener(ProxyHandler({}), _AssetRedirects())
    headers = {'User-Agent': 'esp32-agent-desk-release-check', 'Accept-Encoding': 'identity'}
    if url.startswith(RELEASES_URL + '?'):
        headers.update({'Accept': 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28'})
    request = Request(url, headers=headers, method='GET')
    try:
        response = opener.open(request, timeout=min(HTTP_TIMEOUT, _remaining(deadline)))
    except HTTPError as error:
        error.close()
        raise
    with response:
        if response.status != 200 or response.headers.get('Content-Encoding', 'identity') != 'identity':
            raise ValueError('unexpected release response')
        length = response.headers.get('Content-Length')
        if length is not None:
            if re.fullmatch(r'[0-9]{1,10}', length) is None or int(length) > limit:
                raise ValueError('release response exceeds size limit')
        body = bytearray()
        while len(body) <= limit:
            _remaining(deadline)
            block = response.read1(min(65536, limit + 1 - len(body)))
            if not block:
                break
            body.extend(block)
        _remaining(deadline)
        if len(body) > limit or length is not None and len(body) != int(length):
            raise ValueError('overlong or truncated release response')
        data = json.loads(body.decode('utf-8'), object_pairs_hook=_unique_keys, parse_constant=_invalid_constant)
        return data, response.headers.get('Link', '')


def _asset_urls(release, tag):
    assets = release.get('assets')
    if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
        raise ValueError('invalid release assets')
    for name in (MANIFEST_ASSET, BUNDLE_ASSET):
        matches = [asset for asset in assets if asset.get('name') == name]
        expected_url = f'{DOWNLOAD_ROOT}/{tag}/{name}'
        if len(matches) != 1:
            return None
        asset = matches[0]
        size = asset.get('size')
        if (asset.get('state') != 'uploaded' or type(size) is not int or size <= 0
                or asset.get('browser_download_url') != expected_url):
            return None
    return f'{DOWNLOAD_ROOT}/{tag}/{MANIFEST_ASSET}'


def _compatible(manifest, tag):
    if not isinstance(manifest, dict) or type(manifest.get('schema')) is not int or manifest['schema'] < 1:
        raise ValueError('invalid firmware manifest schema')
    if manifest['schema'] != 1:
        return False
    board, checksum = manifest.get('board'), manifest.get('sha256')
    if (not isinstance(board, str) or not board or manifest.get('version') != tag
            or manifest.get('asset') != BUNDLE_ASSET or not isinstance(checksum, str)
            or _SHA256.fullmatch(checksum) is None):
        raise ValueError('invalid firmware manifest')
    return board == BOARD


def find_release(get_json=_get_json, *, timeout=CHECK_TIMEOUT):
    """Return the newest compatible tag, None for a successful empty search, or raise on failure."""
    deadline = time.monotonic() + timeout
    candidates = {}
    for page in range(1, MAX_PAGES + 1):
        releases, links = get_json(f'{RELEASES_URL}?per_page={PER_PAGE}&page={page}', MAX_RELEASES_BYTES, deadline)
        if not isinstance(releases, list) or len(releases) > PER_PAGE:
            raise ValueError('invalid release list')
        for release in releases:
            if not isinstance(release, dict) or not isinstance(release.get('tag_name'), str):
                raise ValueError('invalid release entry')
            tag = release['tag_name']
            numeric = _VERSION.fullmatch(tag)
            if numeric is None or release.get('draft') is True or release.get('prerelease') is True:
                continue
            if release.get('draft') is not False or release.get('prerelease') is not False:
                raise ValueError('invalid release visibility')
            url = _asset_urls(release, tag)
            if url is not None:
                candidates[tuple(map(int, numeric.groups()))] = (tag, url)
        if _NEXT_LINK.search(links) is None:
            break
    else:
        # GitHub orders pages by release creation, not SemVer. A partial list
        # cannot prove that even its highest tag is the newest compatible one.
        raise ValueError('too many release pages')

    for _, (tag, url) in sorted(candidates.items(), reverse=True):
        manifest, _ = get_json(url, MAX_MANIFEST_BYTES, deadline)
        if _compatible(manifest, tag):
            return tag
    return None


class ReleaseSource:
    """Publish immutable snapshots; the transport tick never waits for GitHub."""

    def __init__(self, lookup=find_release, *, wall=time.time, timeout=CHECK_TIMEOUT):
        self._lookup = lookup
        self._wall = wall
        self._timeout = timeout
        self._latest = _release_frame('checking')

    def _run_check(self, done, result):
        try:
            result.append(self._lookup())
        except _CHECK_ERRORS:
            pass  # Don't expose remote payloads, URLs or local errors on the wire.
        finally:
            done.set()

    def poll(self, stop):
        last_good = (None, None)
        pending = None
        retry = RETRY_MIN
        while not stop.is_set():
            result = []
            completed = False
            if pending is None or pending.is_set():
                self._latest = _release_frame('checking', *last_good)
                pending = threading.Event()
                threading.Thread(target=self._run_check, args=(pending, result),
                                 name='fw-release-http', daemon=True).start()
                completed = pending.wait(self._timeout)
            if stop.is_set():
                return
            if completed and result:
                version = result[0]
                checked = time.strftime('%m-%d %H:%M', time.localtime(self._wall()))
                last_good = (version, checked)
                self._latest = _release_frame('ok' if version is not None else 'none', *last_good)
                delay, retry = POLL_INTERVAL, RETRY_MIN
            else:
                # DNS and OS socket behavior can outlive their configured
                # timeout. Cap the visible check, discard late results, and
                # never accumulate more than one in-flight network worker.
                self._latest = _release_frame('error', *last_good)
                delay, retry = retry, min(retry * 2, RETRY_MAX)
            stop.wait(delay)

    def sample(self):
        return self._latest
