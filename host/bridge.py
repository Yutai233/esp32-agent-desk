"""Run the local DSH relay receiver and publish sanitized snapshots."""

from __future__ import annotations

import argparse
import hmac
import math
import os
import re
import socket
import sys
import threading
import time
from functools import partial
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from .air_quality import AirQualitySource
from .firmware_release import ReleaseSource
from .firmware_status import DEFAULT_MANIFEST, FirmwareSource
from .git_watch import GitAheadSource
from .headset import HeadsetSource
from .model import Aggregator
from .pc import (
    LHM_SENSOR_ENV, TemperatureSource, WindowsSampler,
    find_nvidia_smi, read_gpu_temperature, read_temperature,
)
from .transport import Publisher, add_output_options, make_sink

DEFAULT_PORT = 8765
MAX_BODY = 512
TOKEN_ENV = "AGENT_BUDDY_RELAY_TOKEN"


class RelayServer(ThreadingHTTPServer):
    # Do not create an unbounded thread pool for arbitrary local requests.
    _max_clients = 16

    def __init__(self, port, aggregator, wake, token=None):
        self.aggregator = aggregator
        self.wake = wake
        self.token = token
        self._clients = threading.BoundedSemaphore(self._max_clients)
        super().__init__(("127.0.0.1", port), Handler)

    def process_request(self, request, client_address):
        if self._clients.acquire(blocking=False):
            try:
                super().process_request(request, client_address)
            except BaseException:
                self._clients.release()
                raise
        else:
            self.shutdown_request(request)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._clients.release()

    def handle_error(self, request, client_address):
        # Tracebacks can quote untrusted input; this endpoint has no raw logging.
        pass


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"
    timeout = 2

    def log_message(self, _format, *_args):
        pass

    def _status(self, code):
        self.send_response(code)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def send_error(self, code, message=None, explain=None):
        # Never reflect any request path, method, field or header in the body.
        self._status(code)

    def do_POST(self):
        if self.path != "/event":
            return self._status(404)
        # A browser form cannot send JSON, and browser-origin traffic (including
        # DNS-rebound origins) is explicitly denied; native relay sends no Origin.
        hosts = self.headers.get_all("Host", [])
        if hosts != [f"127.0.0.1:{self.server.server_port}"] or "Origin" in self.headers:
            return self._status(403)
        if self.server.token is not None:
            try:
                authorization = self.headers.get("Authorization", "").encode("ascii")
            except UnicodeEncodeError:
                return self._status(403)
            if not hmac.compare_digest(authorization, self.server.token):
                return self._status(403)
        if self.headers.get_content_type() != "application/json" or "Transfer-Encoding" in self.headers:
            return self._status(415)
        sizes = self.headers.get_all("Content-Length", [])
        if len(sizes) != 1 or re.fullmatch(r"[0-9]{1,9}", sizes[0]) is None:
            return self._status(400)
        length = int(sizes[0])
        if not 0 < length <= MAX_BODY:
            return self._status(413)
        try:
            body = self.rfile.read(length)
            if len(body) != length:
                return self._status(400)
            self.server.aggregator.accept(body)
        except (ValueError, RecursionError):
            return self._status(400)
        except (OSError, socket.timeout):
            return
        self.server.wake.set()
        return self._status(204)


def watch_stdin(stop, wake):
    """Stop the bridge when the parent process closes its stdin pipe.

    An embedding host (the DSH plugin) spawns this process with a stdin pipe and
    never writes to it, so EOF means the host is gone and the bridge must not be
    left behind. Reading one byte at a time keeps the process blocked here instead
    of polling.
    """
    try:
        while not stop.is_set():
            if not sys.stdin.buffer.read(1):
                break
    except (AttributeError, OSError, ValueError):
        pass
    finally:
        stop.set()
        wake.set()


def _air_coordinate(raw):
    try:
        value = float(raw)
    except ValueError:
        raise argparse.ArgumentTypeError('expected a finite coordinate') from None
    if not math.isfinite(value):
        raise argparse.ArgumentTypeError('expected a finite coordinate')
    return value


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    add_output_options(parser)
    parser.add_argument("--listen-port", type=int, default=DEFAULT_PORT, help="Loopback HTTP port (default: %(default)s)")
    parser.add_argument("--git-watch-dir", help="Optional local Git worktree root to monitor")
    parser.add_argument("--air-lat", type=_air_coordinate, help="Optional forecast latitude (requires --air-lon)")
    parser.add_argument("--air-lon", type=_air_coordinate, help="Optional forecast longitude (requires --air-lat)")
    parser.add_argument("--firmware-manifest", default=DEFAULT_MANIFEST,
                        help="Firmware record path (default: %(default)s)")
    parser.add_argument(
        "--lhm-sensor-id", default=os.environ.get(LHM_SENSOR_ENV),
        help=f"Optional legacy CPU temperature SensorId for older firmware (or set {LHM_SENSOR_ENV})",
    )
    parser.add_argument(
        "--stop-on-stdin-eof",
        action="store_true",
        help="Exit when stdin reaches end of file (used by an embedding parent)",
    )
    parser.add_argument("--report-ble-status", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if (args.air_lat is None) != (args.air_lon is None):
        parser.error('--air-lat and --air-lon must be supplied together')
    try:
        air_quality = AirQualitySource(args.air_lat, args.air_lon)
    except ValueError:
        parser.error('--air-lat must be in -90..90 and --air-lon in -180..180')
    if args.report_ble_status and not args.ble:
        parser.error("--report-ble-status requires --ble")
    if not 1 <= args.listen_port <= 65535:
        parser.error("listen port must be in 1..65535")
    token = os.environ.get(TOKEN_ENV)
    if token is not None and re.fullmatch(r"[A-Za-z0-9_-]{16,128}", token) is None:
        parser.error(f"{TOKEN_ENV} must be 16–128 letters, digits, underscores, or hyphens")
    aggregate = Aggregator(require_relay=not args.no_serial)
    wake = threading.Event()
    try:
        server = RelayServer(args.listen_port, aggregate, wake, None if token is None else f"Bearer {token}".encode("ascii"))
    except OSError:
        parser.error("could not bind the requested loopback port")
    with server:
        sink = make_sink(args, parser)
        thread = threading.Thread(target=server.serve_forever, name="relay-http", daemon=True)
        thread.start()
        stop = threading.Event()
        sensor_id = (args.lhm_sensor_id or "").strip()
        nvidia_smi = find_nvidia_smi()
        temperatures = {}
        if nvidia_smi is not None:
            temperatures["gpu_temp"] = TemperatureSource(partial(read_gpu_temperature, nvidia_smi))
        if sensor_id:
            # Still supply the distinct legacy field if explicitly configured for an older board.
            temperatures["temp"] = TemperatureSource(partial(read_temperature, sensor_id))
        sampler = WindowsSampler()

        def sample_pc():
            return {**sampler.sample(), "gpu_temp": None,
                    **{field: source.sample() for field, source in temperatures.items()}}

        headset = HeadsetSource() if sys.platform == 'win32' else None
        git_watch = GitAheadSource(args.git_watch_dir)
        firmware = FirmwareSource(args.firmware_manifest)
        release = ReleaseSource()
        publisher = Publisher(sink, sample_pc if sys.platform == 'win32' or temperatures else None,
                              headset.snapshot if headset else None, git_sample=git_watch.sample,
                              firmware_sample=firmware.sample, release_sample=release.sample,
                              air_sample=air_quality.sample)
        if air_quality.selected:
            threading.Thread(target=air_quality.poll, args=(stop,), name='air-quality', daemon=True).start()
        threading.Thread(target=firmware.poll, args=(stop,), name='fw-build', daemon=True).start()
        threading.Thread(target=release.poll, args=(stop,), name='fw-release', daemon=True).start()
        if args.git_watch_dir:
            threading.Thread(target=git_watch.poll, args=(stop,), name='git-watch', daemon=True).start()
        headset_thread = None
        if headset:
            headset_thread = threading.Thread(target=headset.poll, args=(stop, wake), name='pc-headset', daemon=True)
            headset_thread.start()
        for field, source in temperatures.items():
            threading.Thread(target=source.poll, args=(stop,), name=f"pc-{field}", daemon=True).start()
        if args.stop_on_stdin_eof:
            threading.Thread(target=watch_stdin, args=(stop, wake), name="stdin-eof", daemon=True).start()
        link_status = None
        has_connected = False
        try:
            while not stop.is_set():
                wake.clear()
                publisher.tick(time.monotonic(), aggregate.snapshot(), aggregate.take_approval_cue)
                if args.report_ble_status:
                    ready = sink.link.ready
                    has_connected = has_connected or ready
                    new_status = 'connected' if ready else ('retrying' if has_connected or sink.link.retrying else 'waiting')
                    if new_status != link_status:
                        print(f'AGENT_BUDDY_BLE_STATUS:{new_status}', file=sys.stderr, flush=True)
                        link_status = new_status
                wake.wait(0.1)
        except (KeyboardInterrupt, BrokenPipeError):
            return 0
        finally:
            stop.set()
            sink.close()
            if headset_thread:
                headset.close()
                headset_thread.join(timeout=2)
            server.shutdown()
            thread.join()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
