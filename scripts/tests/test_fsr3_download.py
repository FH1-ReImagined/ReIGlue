"""Run the FSR 3 and SMAA CMake fetches against a loopback-only, single-asset manifest."""

import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time
import unittest


CMAKE = Path(__file__).resolve().parents[2] / "cmake"
PAYLOAD = b"fixture license\n"


class PinnedDownload:
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "_deps" / self.cache / self.asset
        self.source.parent.mkdir(parents=True)
        self.source.write_bytes(b"old")
        self.requests = []
        self.times = []
        self.responses = []
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                fixture.times.append(time.monotonic())
                source = fixture.source
                fixture.requests.append((self.path, source.read_bytes() if source.exists() else None))
                code, body = fixture.responses.pop(0) if fixture.responses else (404, b"")
                self.send_response(code)
                self.send_header("Content-Length", str(len(PAYLOAD)))
                self.end_headers()
                if code == 200:
                    self.wfile.write(body)

            def log_message(self, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        thread = threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)

        # Run the production cache and download code. Only the manifest and host are fixtures.
        script = 'cmake_minimum_required(VERSION 3.25)\n' + self.module(
            f"http://127.0.0.1:{server.server_port}", hashlib.sha256(PAYLOAD).hexdigest())
        script = script.replace("${CMAKE_CURRENT_LIST_DIR}", CMAKE.as_posix())
        self.assertNotIn("https://", script)
        (self.root / "test.cmake").write_text(script, encoding="utf-8")

    def fetch(self, *responses, local=False, success=False):
        original = self.source.read_bytes() if self.source.exists() else None
        self.responses.extend(responses)
        args = [f"-DREXGLUE_FSR3_SDK={self.source.parent.as_posix()}"] if local else []
        run = subprocess.run(
            ["cmake", *args, "-P", "test.cmake"], cwd=self.root, timeout=20,
            env={**os.environ, "NO_PROXY": "127.0.0.1", "no_proxy": "127.0.0.1"},
            capture_output=True, text=True,
        )
        self.assertEqual(run.returncode == 0, success, run.stdout + run.stderr)
        self.assertEqual(self.requests, [("/" + self.asset, original)] * len(responses))
        for delay, (start, end) in enumerate(zip(self.times, self.times[1:]), 1):
            self.assertIn(f" in {delay}s:", run.stdout)
            self.assertGreaterEqual(end - start, delay - 0.05)
        self.assertEqual(list(self.source.parent.iterdir()), [self.source] if success or original else [])
        if self.source.exists():
            self.assertEqual(self.source.read_bytes(), PAYLOAD if success else original)
        stamp = self.root / self.stamp
        self.assertEqual(stamp.exists(), success)
        return run.stderr

    def test_server_error_and_truncated_transfer_recover(self):
        self.fetch((503, b""), (200, PAYLOAD[:2]), (200, PAYLOAD), success=True)

    def test_retry_limit(self):
        self.source.unlink()
        self.fetch(*[(503, b"")] * 3)

    def test_not_found_is_permanent(self):
        self.fetch((404, b""))

    def test_wrong_hash_is_permanent(self):
        self.assertIn("SHA-256", self.fetch((200, b"x" * len(PAYLOAD))))

    def test_valid_cache_needs_no_requests(self):
        self.source.write_bytes(PAYLOAD)
        self.fetch(success=True)


class Fsr3Download(PinnedDownload, unittest.TestCase):
    cache = "fidelityfx-fsr3-fixture"
    asset = "LICENSE.txt"
    stamp = "_deps/fh1-fsr3-sources/fh1_fsr3_sources.inc.stamp"

    def module(self, base, digest):
        module = (CMAKE / "ForzaFsr3Sdk.cmake").read_text(encoding="utf-8")
        script = module[:module.index("set(_fh1_fsr3_revision ")]
        script += f'set(_fh1_fsr3_revision "fixture")\nset(_fh1_fsr3_base "{base}")\n'
        script += module[module.index("if(NOT REXGLUE_FSR3_SDK)"):module.index("set(_fh1_fsr3_files")]
        script += f'set(_fh1_fsr3_files "{self.asset}" "{digest}")\n'
        return script + module[module.index("set(FH1_FSR3_GENERATED "):]

    def test_local_override_is_never_fetched(self):
        self.assertIn("REXGLUE_FSR3_SDK", self.fetch(local=True))


class SmaaDownload(PinnedDownload, unittest.TestCase):
    cache = "smaa-fixture"
    asset = "SMAA.hlsl"
    stamp = "fh1-smaa/source.stamp"

    def module(self, base, digest):
        module = (CMAKE / "ForzaSmaa.cmake").read_text(encoding="utf-8")
        script = module[:module.index("set(_smaa_revision ")]
        script += 'set(_smaa_revision "fixture")\n'
        script += module[module.index("set(_smaa_root "):module.index("set(_smaa_files")]
        script += f'set(_smaa_files "{self.asset}" "{digest}")\n'
        script += module[module.index("list(LENGTH _smaa_files"):module.index("target_include_directories(")]
        return script.replace("https://raw.githubusercontent.com/iryoku/smaa/${_smaa_revision}", base)
