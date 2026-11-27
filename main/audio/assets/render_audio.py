"""Render the pinned Foley presets in local Chromium, then convert the WAVs for I2S."""

import argparse
import hashlib
import io
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import tempfile
from threading import Event, Thread
import urllib.request
import wave

import numpy as np
from scipy.signal import resample_poly


HERE = Path(__file__).resolve().parent
COMMIT = "d094376ce3c9e2ef8ae25525db852edf15bd283b"
SOURCE = f"https://raw.githubusercontent.com/eakbulut/foley/{COMMIT}/src/foley.js"
SOURCE_SHA256 = "97c823c9c29712bf934b9719d25c179d9d19b1778d9ad9f7e32ee92a00bcfd2e"

RENDER = b'''
import {set, toWav, version} from "/foley.js";

try {
    if (version !== "2.9.0") throw new Error(`Unexpected Foley version: ${version}`);
    for (const [asset, cue, theme] of [["approval", "success", "glass"], ["tick", "tick", "default"]]) {
        // Foley's noise and impulse response use Math.random. Fix only the
        // stream, not the waveform, to make a repeatable preset render.
        let seed = 0x464f4c59;
        Math.random = () => ((seed = (Math.imul(1664525, seed) + 1013904223) >>> 0) / 4294967296);
        set({theme, transpose: 0, space: 0.22});
        const response = await fetch(`/${asset}`, {method: "POST", body: await toWav(cue)});
        if (!response.ok) throw new Error(`Could not store ${asset}: ${response.status}`);
    }
} catch (e) {
    await fetch("/error", {method: "POST", body: String(e.stack || e)});
}
'''


def render_foley(browser: Path, source: bytes) -> dict[str, bytes]:
    results = {}
    done = Event()
    pages = {
        "/": ("text/html", b'<!doctype html><meta charset="utf-8"><script type="module" src="/render.js"></script>'),
        "/render.js": ("text/javascript", RENDER),
        "/foley.js": ("text/javascript", source),
    }

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path not in pages:
                self.send_error(404)
                return
            mime, body = pages[self.path]
            self.send_response(200)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Content-Security-Policy", "default-src 'none'; script-src 'self'; connect-src 'self'")
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            if self.path not in {"/approval", "/tick", "/error"}:
                self.send_error(404)
                return
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length < 2_000_000:
                self.send_error(400)
                return
            results[self.path[1:]] = self.rfile.read(length)
            self.send_response(204)
            self.end_headers()
            if "error" in results or {"approval", "tick"} <= results.keys():
                done.set()

        def log_message(self, format, *args):
            pass

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        command = [str(browser), "--headless=new", "--no-first-run", "--disable-background-networking",
                   f"--user-data-dir={profile}", f"http://127.0.0.1:{server.server_port}/"]
        try:
            with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as edge:
                try:
                    if not done.wait(25):
                        raise RuntimeError("Local Chromium did not render the Foley WAVs within 25 seconds")
                finally:
                    edge.terminate()
        finally:
            server.shutdown()
            thread.join()
    if "error" in results:
        raise RuntimeError(results["error"].decode(errors="replace"))
    return results


def convert(wav: bytes, channels: int, path: Path) -> None:
    with wave.open(io.BytesIO(wav), "rb") as audio:
        if (audio.getframerate(), audio.getsampwidth(), audio.getnchannels()) != (44100, 2, channels):
            raise ValueError(f"{path.name}: expected 44100 Hz, 16-bit, {channels} channel(s)")
        frames = audio.getnframes()
        raw = audio.readframes(frames)
        if len(raw) != frames * 2 * channels:
            raise ValueError(f"{path.name}: truncated WAV")
    samples = np.frombuffer(raw, dtype="<i2").reshape(-1, channels).mean(axis=1)
    down = resample_poly(samples, 1, 2, window=("kaiser", 5.0), padtype="constant")
    pcm = np.clip(np.rint(down), -32768, 32767).astype("<i2")
    if pcm.size != (frames + 1) // 2 or not np.any(pcm):
        raise ValueError(f"{path.name}: invalid render")
    payload = pcm.tobytes()
    path.write_bytes(payload)
    print(f"{path.name}: {pcm.size} samples, {pcm.size/22050:.6f}s, {len(payload)} bytes, "
          f"peak {np.max(np.abs(pcm.astype('int32')))}, sha256 {hashlib.sha256(payload).hexdigest()}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", type=Path, required=True, help="Edge or another Chromium executable")
    parser.add_argument("--output-dir", type=Path, default=HERE, help="Write PCM files to a separate directory")
    parser.add_argument("--foley-js", type=Path, help="Use a locally downloaded copy of the pinned module")
    parser.add_argument("--finished-wav", type=Path, help="Convert the local finished cue WAV; never served or uploaded")
    args = parser.parse_args()
    if args.foley_js:
        source = args.foley_js.read_bytes()
    else:
        with urllib.request.urlopen(SOURCE, timeout=20) as response:
            source = response.read()
    if hashlib.sha256(source).hexdigest() != SOURCE_SHA256:
        raise ValueError("Foley source differs from the pinned upstream module")
    rendered = render_foley(args.browser.resolve(strict=True), source)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name, wav in rendered.items():
        convert(wav, 2, args.output_dir / f"{name}.pcm")
    if args.finished_wav:
        convert(args.finished_wav.read_bytes(), 1, args.output_dir / "finished.local.pcm")


if __name__ == "__main__":
    main()
