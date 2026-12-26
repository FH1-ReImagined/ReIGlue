"""Run the FSR 3 CMake fetch against a loopback-only, single-asset manifest."""

import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import unittest


MODULE = Path(__file__).resolve().parents[2] / "cmake" / "ForzaFsr3Sdk.cmake"
PAYLOAD = b"fixture license\n"


class Fsr3Download(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "_deps" / "fidelityfx-fsr3-fixture" / "LICENSE.txt"
        self.source.parent.mkdir(parents=True)
        self.source.write_bytes(b"old")
        self.requests = []
        self.responses = []
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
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

        # Keep the real cache and explicit-checkout paths. Never contact the upstream host.
        module = MODULE.read_text(encoding="utf-8")
        script = "cmake_minimum_required(VERSION 3.25)\n"
        script += module[:module.index("set(_fh1_fsr3_revision ")] + f"""
set(_fh1_fsr3_revision "fixture")
set(_fh1_fsr3_base "http://127.0.0.1:{server.server_port}")
"""
        script += module[module.index("if(NOT REXGLUE_FSR3_SDK)"):module.index("set(_fh1_fsr3_files")]
        script += f'set(_fh1_fsr3_files "LICENSE.txt" "{hashlib.sha256(PAYLOAD).hexdigest()}")\n'
        script += module[module.index("set(FH1_FSR3_GENERATED "):]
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
        self.assertEqual(self.requests, [("/LICENSE.txt", original)] * len(responses))
        self.assertEqual(list(self.source.parent.iterdir()), [self.source] if success or original else [])
        if self.source.exists():
            self.assertEqual(self.source.read_bytes(), PAYLOAD if success else original)
        stamp = self.root / "_deps/fh1-fsr3-sources/fh1_fsr3_sources.inc.stamp"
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

    def test_local_override_is_never_fetched(self):
        self.assertIn("REXGLUE_FSR3_SDK", self.fetch(local=True))

    def test_valid_cache_needs_no_requests(self):
        self.source.write_bytes(PAYLOAD)
        self.fetch(success=True)
