"""End-to-end Linux tests for mastery reporting (runtime/net_results.c) and mastery fetching
(runtime/net_discord.c + runtime/net_http.h) against a local HTTP server."""
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "linux"))

IS_LINUX = sys.platform.startswith("linux")
if IS_LINUX:
    import toolchain  # noqa: E402
    HAVE_LINUX_CC = os.path.exists(toolchain.CLANG) or shutil.which(toolchain.CLANG) is not None
else:
    HAVE_LINUX_CC = False

HARNESS_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "net_discord.h"
#include "net_results.h"

int account_nsa_hex(char out[17]) { strcpy(out, "00000000000000a1"); return 1; }
const char *net_relay_address(void) { return getenv("TEST_LOBBY"); }
int net_means_official_lobby(const char *host) {
    const char *want = getenv("TEST_LOBBY");
    return host && want && strcmp(host, want) == 0;
}
const char *net_official_lobby(void) { return getenv("TEST_LOBBY"); }
int net_configured(void) { return 1; }
int net_region_override(char *out, int cap) {
    const char *want = getenv("TEST_LOBBY");
    if (!want || !*want) return 0;
    snprintf(out, (size_t)cap, "%s", want);
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "post")) {
        MatchPlayed m;
        memset(&m, 0, sizeof m);
        m.id = 0x123456789abcdef0ull;
        m.rollback = 1;
        m.mode = 14;
        m.players = 2;
        m.seconds = 95;
        m.exact = 1;
        m.mastery.have = 1;
        m.mastery.me = 0;
        m.mastery.end = MASTERY_END_NORMAL;
        m.mastery.left = -1;
        m.mastery.stock_start = 3;
        m.mastery.n = 2;
        strcpy(m.mastery.p[0].fighter, "mario");
        m.mastery.p[0].stocks = 2;
        m.mastery.p[0].place = 1;
        strcpy(m.mastery.p[1].fighter, "edge");
        m.mastery.p[1].stocks = 0;
        m.mastery.p[1].place = 2;
        results_match_played(&m);
        Sleep(800);
        return 0;
    }
    if (!strcmp(argv[1], "fetch")) {
        DiscordMastery dm;
        int ok = discord_mastery_fetch(&dm);
        long long mario = -1, edge = -1, link = -1;
        int hm = discord_mastery_of(&dm, discord_fighter_of_key("mario"), &mario);
        int he = discord_mastery_of(&dm, discord_fighter_of_key("edge"), &edge);
        int hl = discord_mastery_of(&dm, discord_fighter_of_key("link"), &link);
        printf("ok=%d answers=%d mario=%d:%lld edge=%d:%lld link=%d:%lld\n",
               ok, dm.answers, hm, mario, he, edge, hl, link);
        return 0;
    }
    return 2;
}
"""


@unittest.skipUnless(IS_LINUX and HAVE_LINUX_CC, "Linux + clang only")
class LinuxMasteryHttp(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="os_linux_mastery_")
        harness = os.path.join(cls.tmp, "harness.c")
        with open(harness, "w", encoding="utf-8") as f:
            f.write(HARNESS_C)
        cls.exe = os.path.join(cls.tmp, "mastery_harness")
        cmd = [
            toolchain.CLANG, "-O1", "-pthread",
            "-D_GNU_SOURCE", "-D_REENTRANT",
            "-I", str(ROOT / "runtime"),
            "-I", str(ROOT / "runtime" / "linux" / "include"),
            "-I", os.path.join(toolchain.DXVK_INCLUDE, "windows"),
            harness,
            str(ROOT / "runtime" / "net_results.c"),
            str(ROOT / "runtime" / "net_discord.c"),
            str(ROOT / "runtime" / "net_discord_core.c"),
            str(ROOT / "runtime" / "linux" / "win32.c"),
            "-o", cls.exe, "-lpthread",
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            shutil.rmtree(cls.tmp, ignore_errors=True)
            raise RuntimeError("failed to compile Linux mastery harness:\n" + r.stdout + r.stderr)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def _run_server(self, handler_cls):
        srv = HTTPServer(("127.0.0.1", 0), handler_cls)
        th = threading.Thread(target=srv.serve_forever, daemon=True)
        th.start()
        self.addCleanup(srv.shutdown)
        self.addCleanup(srv.server_close)
        return f"127.0.0.1:{srv.server_address[1]}"

    def test_post_match_played_with_ticket_and_unknown_player_retry(self):
        seen = []

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, fmt, *args): pass

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length).decode("utf-8")
                seen.append((self.path, dict(self.headers), json.loads(raw)))
                if len(seen) == 1:
                    body = b'{"error":"unknown player"}'
                    self.send_response(403)
                else:
                    body = b'{"ok":true}'
                    self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        addr = self._run_server(Handler)
        env = {
            **os.environ,
            "TEST_LOBBY": addr,
            "SSBU_RESULTS_LOBBY": addr,
            "SSBU_ONLINE_TICKET": "test-ticket-abc123",
        }
        r = subprocess.run([self.exe, "post"], capture_output=True, text=True, env=env, timeout=15)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(seen), 2, f"expected unknown-player retry, got {len(seen)} requests\nstderr:\n{r.stderr}")
        for path, hdrs, payload in seen:
            self.assertEqual(path, "/match/played")
            self.assertEqual(hdrs.get("X-OpenSmash-Ticket"), "test-ticket-abc123")
            data = json.loads(payload["data"])
            self.assertEqual(data["mode"], "quickplay")
            self.assertEqual(data["mastery"]["me"], 0)
            self.assertEqual(data["mastery"]["players"][0]["fighter"], "mario")
        self.assertNotIn("key", seen[0][2])
        self.assertEqual(seen[1][2].get("key"), "00000000000000a1")
        self.assertIn("HTTP 200", r.stderr)

    def test_fetch_mastery_content_length_and_chunked_and_401(self):
        mode = {"kind": "cl"}
        seen_tickets = []

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, fmt, *args): pass

            def do_GET(self):
                seen_tickets.append((self.path, self.headers.get("X-OpenSmash-Ticket")))
                payload = b'{"fighters":[{"fighter":"mario","points":1250,"veteran":100},{"fighter":"edge","points":400,"veteran":0}]}'
                if mode["kind"] == "401":
                    body = b'{"error":"bad ticket"}'
                    self.send_response(401)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                elif mode["kind"] == "chunked":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    p1, p2 = payload[:37], payload[37:]
                    self.wfile.write(f"{len(p1):x}\r\n".encode() + p1 + b"\r\n")
                    self.wfile.write(f"{len(p2):x};ext=1\r\n".encode() + p2 + b"\r\n0\r\n\r\n")
                else:
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)

        addr = self._run_server(Handler)
        env = {**os.environ, "TEST_LOBBY": addr, "SSBU_ONLINE_TICKET": "ticket-fetch-xyz"}

        # Content-Length
        r = subprocess.run([self.exe, "fetch"], capture_output=True, text=True, env=env, timeout=15)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "ok=1 answers=1 mario=1:1350 edge=1:400 link=1:0")

        # Transfer-Encoding: chunked
        mode["kind"] = "chunked"
        r = subprocess.run([self.exe, "fetch"], capture_output=True, text=True, env=env, timeout=15)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "ok=1 answers=1 mario=1:1350 edge=1:400 link=1:0")

        # HTTP 401 rejected
        mode["kind"] = "401"
        r = subprocess.run([self.exe, "fetch"], capture_output=True, text=True, env=env, timeout=15)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "ok=0 answers=0 mario=0:0 edge=0:0 link=0:0")

        self.assertEqual(seen_tickets, [("/mastery/me", "ticket-fetch-xyz")] * 3)


if __name__ == "__main__":
    unittest.main()
