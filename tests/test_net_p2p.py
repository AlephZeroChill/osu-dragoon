"""OpenSmash-Dragoon P2P side channel tests (runtime/net_relay.c).

Exercises two real netplay clients (tools/dev/netv3test.c) behind a relay-only official-style lobby
(never sends T_PEERS, never introduces peers), plus fake STUN servers and simulated NAT routers:
  1. Two P2P-enabled Dragoon clients negotiate direct P2P over the relay (OFFER -> ADDR -> T_PUNCH)
     and route both rollback (NET_RB_PORT 7701) and Quickplay/Pia (ldn_in_network=0) traffic directly
     over T_DIRECT, bypassing the relay.
  2. Vanilla peer (never replies to DP2P OFFER): NO IP/ADDR packet is ever sent; falls back to relay.
  3. Relay-mode Dragoon peer (P2P toggled off): immediately sends DECLINE; NO IP/ADDR packet is ever
     sent; traffic stays on the relay.
  4. Incompatible NATs (two random symmetric NATs without UPnP/NAT-PMP): hole punching fails and
     traffic seamlessly stays on the relay; compatible NATs (symmetric + address-restricted cone,
     sequential symmetric + dual-STUN guessing, symmetric + NAT-PMP) punch through directly!
  5. Live runtime toggle (P2P -> Relay -> P2P) and mid-match path loss (SSBU_NET_TEST_BLOCK):
     immediate fallback to relay with zero dropped messages.
  6. Protocol v3 W_RB lobby: rollback traffic still goes direct over T_DIRECT (not T_RB) once P2P is up.
"""
import os
import shutil
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_net_client_v3 import ClientTest, Game, HAVE_CLANG, build, until  # noqa: E402
import netproto as R  # noqa: E402

NET_P2P_OFF = 0
NET_P2P_OFFERING = 1
NET_P2P_DECLINED = 2
NET_P2P_PUNCHING = 3
NET_P2P_DIRECT = 4
NET_P2P_RELAYED = 5
RB_PORT = 7701
OLD_EOS_PORT = 7702
PIA_PORT = 54321


class FakeStun:
    """Minimal RFC 5389 STUN Binding server on 127.0.0.1 returning XOR-MAPPED-ADDRESS."""
    def __init__(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.s.settimeout(0.1)
        self.port = self.s.getsockname()[1]
        self.on = True
        self.requests = 0
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while self.on:
            try:
                data, at = self.s.recvfrom(512)
            except OSError:
                continue
            if len(data) < 20 or data[0:2] != b'\x00\x01' or data[4:8] != b'\x21\x12\xa4\x42':
                continue
            self.requests += 1
            ip_int = struct.unpack('!I', socket.inet_aton(at[0]))[0]
            xport = at[1] ^ 0x2112
            xip = ip_int ^ 0x2112A442
            attr = struct.pack('!HHBBHI', 0x0020, 8, 0, 1, xport, xip)
            resp = struct.pack('!HHI', 0x0101, len(attr), 0x2112A442) + data[8:20] + attr
            self.s.sendto(resp, at)

    def close(self):
        self.on = False
        self.s.close()


class FakeGateway:
    """Minimal NAT-PMP gateway on 127.0.0.1 (mirrors test_net_nat.py)."""
    def __init__(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.s.settimeout(0.1)
        self.port = self.s.getsockname()[1]
        self.on = True
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while self.on:
            try:
                q, at = self.s.recvfrom(1100)
            except OSError:
                continue
            if len(q) >= 2 and q[0] == 2:
                self.s.sendto(struct.pack('>BBHI', 0, 128 + (q[1] & 127), 1, 1), at)
            elif len(q) >= 12 and q[0] == 0 and q[1] == 1:
                inner, want, life = struct.unpack_from('>HHI', q, 4)
                self.s.sendto(struct.pack('>BBHIHHI', 0, 129, 0, 1, inner, inner if life else 0, life), at)

    def close(self):
        self.on = False
        self.s.close()


class RelayOnlyLobby:
    """A minimal official-style relay-only lobby on 127.0.0.1.

    Never sends T_PEERS, never advertises W_INTRODUCES or a PROBE port — purely assigns 10.13.0.x
    addresses and relays T_DATA (and T_RB in v3 when with_rb=True) between joined clients.
    Also records every relayed T_DATA / T_RB payload so tests can assert zero IP leakage and zero
    relayed traffic once P2P is established.
    """
    def __init__(self, proto=2, with_rb=False):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.s.settimeout(0.1)
        self.port = self.s.getsockname()[1]
        self.proto = proto
        self.with_rb = with_rb
        self.on = True
        self.clients = {}       # addr -> (ip, cookie, proto)
        self.by_ip = {}         # ip -> (addr, proto)
        self.next_ip = R.SUBNET + 2
        self.relayed = []       # list of (src, dst, sport, dport, payload)
        self.lock = threading.Lock()
        threading.Thread(target=self.serve, daemon=True).start()

    def register_fake_peer(self, addr):
        """Register an in-process synthetic peer (e.g. vanilla client) and return its virtual IP."""
        with self.lock:
            ip = self.next_ip
            self.next_ip += 1
            self.by_ip[ip] = (addr, self.proto)
            return ip

    def serve(self):
        while self.on:
            try:
                data, at = self.s.recvfrom(65536)
            except OSError:
                continue
            if len(data) < 4 or data[0:2] != b'SN':
                continue
            ver, typ = data[2], data[3]
            if typ == R.JOIN and len(data) >= 12:
                nonce = struct.unpack_from('>Q', data, 4)[0]
                if ver > self.proto:
                    rej = b'SN' + bytes([ver, R.REJECT]) + struct.pack('>QB', nonce, 2) + b'v2 only'.ljust(64, b'\0')
                    self.s.sendto(rej, at)
                    continue
                with self.lock:
                    if at not in self.clients:
                        ip = self.next_ip
                        self.next_ip += 1
                        cookie = 0xCAFE000000000000 | ip
                        self.clients[at] = (ip, cookie, ver)
                        self.by_ip[ip] = (at, ver)
                    ip, cookie, _ = self.clients[at]
                flags = 1 | (16 if (ver == 3 and self.with_rb) else 0)   # W_LOBBY (| W_RB), NO W_INTRODUCES!
                wel = b'SN' + bytes([ver, R.WELCOME]) + struct.pack('>QIQBB', nonce, ip, cookie, flags, 0)
                self.s.sendto(wel, at)
            elif typ == R.PING and len(data) >= 20:
                t_sent = struct.unpack_from('>Q', data, 12)[0]
                with self.lock:
                    n = len(self.by_ip)
                pong = b'SN' + bytes([ver, R.PONG]) + struct.pack('>QHHB', t_sent, n, 0, 0)
                if ver == 3:
                    pong += struct.pack('>HH', 0, n)
                self.s.sendto(pong, at)
            elif typ == R.DATA and len(data) >= 16:
                src, dst, sport, dport = struct.unpack_from('>IIHH', data, 4)
                payload = data[16:]
                with self.lock:
                    self.relayed.append((src, dst, sport, dport, payload))
                    target = self.by_ip.get(dst)
                if target:
                    t_addr, t_ver = target
                    pkt = b'SN' + bytes([t_ver, R.DATA]) + data[4:]
                    self.s.sendto(pkt, t_addr)
            elif typ == 16 and len(data) > 16:   # T_RB (net_relay.c enum { T_RB = 16 })
                dst = struct.unpack_from('>I', data, 12)[0]
                payload = data[16:]
                with self.lock:
                    c = self.clients.get(at)
                    if not c:
                        continue
                    src = c[0]
                    self.relayed.append((src, dst, RB_PORT, RB_PORT, payload))
                    target = self.by_ip.get(dst)
                if target:
                    t_addr, t_ver = target
                    pkt = b'SN' + bytes([t_ver, 16]) + struct.pack('>I', src) + payload
                    self.s.sendto(pkt, t_addr)

    def clear_relayed(self):
        with self.lock:
            self.relayed.clear()

    def relayed_copy(self):
        with self.lock:
            return list(self.relayed)

    def close(self):
        self.on = False
        self.s.close()


@unittest.skipUnless(HAVE_CLANG, "needs clang on x86-64 Linux / Apple silicon macOS / Windows")
class P2pSideChannelTests(ClientTest):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.mkdtemp(prefix='netp2ptest_')
        cls.exe = build(cls.folder)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.folder, ignore_errors=True)

    def setUp(self):
        super().setUp()
        self.closables = []

    def tearDown(self):
        super().tearDown()
        for c in reversed(self.closables):
            c.close()

    def track(self, obj):
        self.closables.append(obj)
        return obj

    def spawn(self, lobby, name, p2p=None, protocol=2, stun1=None, stun2=None, **more):
        env = dict(SSBU_NET_DIRECT='0')
        if p2p is not None:
            env['SSBU_NET_P2P'] = '1' if p2p else '0'
        if stun1 is not None:
            env['SSBU_ONLINE_STUN'] = stun1
        if stun2 is not None:
            env['SSBU_ONLINE_STUN2'] = stun2
        env.update(more)
        g = self.game(f'127.0.0.1:{lobby.port}', protocol=protocol, name=name, **env)
        g.join()
        return g

    def p2p_state(self, g, dst, want=-1, secs=0.0):
        return int(g.ask(f'p2p_state {dst} {want} {secs}', max(10.0, secs + 5.0)).split()[1])

    def rb_counts(self, g):
        return tuple(map(int, g.ask('rb_counts').split()[1:]))

    def test_two_dragoon_p2p_rollback_and_pia_over_relay_only_lobby(self):
        """Two P2P-enabled Dragoon clients on a relay-only lobby punch through directly for BOTH
        rollback (port 7701) and Quickplay/Pia (ldn_in_network=0) datagrams."""
        lobby = self.track(RelayOnlyLobby(proto=2))
        stun = self.track(FakeStun())
        a = self.spawn(lobby, 'Alice', stun1=f'127.0.0.1:{stun.port}', stun2='off')
        b = self.spawn(lobby, 'Bob', stun1=f'127.0.0.1:{stun.port}', stun2='off')
        self.assertEqual(int(a.ask('p2p_enabled').split()[1]), 1)
        self.assertEqual(int(b.ask('p2p_enabled').split()[1]), 1)
        a.ask('ldn_on 0')   # Quickplay / Battle Arena: not in a Local Wireless room
        b.ask('ldn_on 0')
        a.ask('rb_on 1')
        b.ask('rb_on 1')

        # Simulate match negotiation: both note each other as peers
        a.ask(f'p2p_peer {b.ip}')
        b.ask(f'p2p_peer {a.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(a.log))
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(b.log))
        self.assertTrue(until(lambda: stun.requests > 0, 2.0))

        # Clear lobby log; send both rollback and Pia packets and verify they NEVER touch the relay!
        lobby.clear_relayed()
        a.ask(f'rb_send {b.ip} {b"rb-direct-1".hex()}')
        b.ask(f'rb_send {a.ip} {b"rb-direct-2".hex()}')
        a.datagram(b.ip, b'pia-direct', sport=PIA_PORT, dport=PIA_PORT)

        got_b, got_a = [], []
        self.assertTrue(until(lambda: (got_b.extend(b.received()), any(d[4] == b'rb-direct-1' for d in got_b) and any(d[4] == b'pia-direct' for d in got_b))[-1], 3.0))
        self.assertTrue(until(lambda: (got_a.extend(a.received()), any(d[4] == b'rb-direct-2' for d in got_a))[-1], 3.0))
        # Verify rb_in_direct > 0 on both and zero game/rb traffic went through the lobby
        self.assertGreaterEqual(self.rb_counts(b)[2], 1, ''.join(b.log))
        self.assertGreaterEqual(self.rb_counts(a)[2], 1, ''.join(a.log))
        relayed_payloads = [p[4] for p in lobby.relayed_copy()]
        self.assertNotIn(b'rb-direct-1', relayed_payloads)
        self.assertNotIn(b'rb-direct-2', relayed_payloads)
        self.assertNotIn(b'pia-direct', relayed_payloads)
        st = a.ask('status')
        self.assertIn(', P2P ', st)
        self.assertNotIn('10.13.', st)
        self.assertNotIn('127.0.0.1', st)

    def test_protocol_v3_w_rb_goes_direct(self):
        """Even on a protocol v3 lobby with W_RB (which normally routes non-room rollback via T_RB),
        side-channel P2P routes rollback straight via T_DIRECT."""
        lobby = self.track(RelayOnlyLobby(proto=3, with_rb=True))
        stun = self.track(FakeStun())
        a = self.spawn(lobby, 'V3A', p2p=True, protocol=3, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        b = self.spawn(lobby, 'V3B', p2p=True, protocol=3, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        a.ask('rb_on 1')
        b.ask('rb_on 1')
        a.ask(f'p2p_peer {b.ip}')
        b.ask(f'p2p_peer {a.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(a.log))
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(b.log))
        lobby.clear_relayed()
        a.ask(f'rb_send {b.ip} {b"v3-direct-rb".hex()}')
        got_b = []
        self.assertTrue(until(lambda: (got_b.extend(b.received()), any(d[4] == b'v3-direct-rb' for d in got_b))[-1], 3.0))
        self.assertGreaterEqual(self.rb_counts(b)[2], 1)
        self.assertEqual(self.rb_counts(b)[4], 0)   # zero in_lobby!
        self.assertNotIn(b'v3-direct-rb', [p[4] for p in lobby.relayed_copy()])

    def test_vanilla_peer_never_receives_ip_and_falls_back_to_relay(self):
        """A vanilla OpenSmash client ignores DP2P OFFER. Dragoon must NEVER send DP2P ADDR (IP/port)
        and must seamlessly keep sending rollback/game traffic through the lobby relay."""
        lobby = self.track(RelayOnlyLobby(proto=2))
        stun = self.track(FakeStun())
        # Synthetic vanilla client socket registered on the lobby
        vanilla_sock = self.track(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        vanilla_sock.bind(('127.0.0.1', 0))
        vanilla_sock.settimeout(0.1)
        vanilla_ip = lobby.register_fake_peer(vanilla_sock.getsockname())

        a = self.spawn(lobby, 'Dragoon', p2p=True, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        a.ask('rb_on 1')
        a.ask(f'p2p_peer {vanilla_ip}')
        # Wait past P2P_OFFER_MS (4 s) -> transitions to RELAYED
        self.assertEqual(self.p2p_state(a, vanilla_ip, NET_P2P_RELAYED, 6.5), NET_P2P_RELAYED, ''.join(a.log))
        # Inspect every packet relayed to vanilla: OFFER (kind=1) only, NEVER ADDR (kind=3)!
        relayed = [p for p in lobby.relayed_copy() if p[1] == vanilla_ip]
        dp2p_kinds = [p[4][6] for p in relayed if len(p[4]) >= 8 and p[4][0] == 10 and p[4][1:5] == b'DP2P']
        self.assertIn(1, dp2p_kinds)
        self.assertNotIn(3, dp2p_kinds, 'ADDR (IP/port) must NEVER be sent to a vanilla peer!')
        # Rollback traffic still reaches vanilla over the relay
        a.ask(f'rb_send {vanilla_ip} {b"hello-vanilla".hex()}')
        self.assertTrue(until(lambda: any(p[4] == b'hello-vanilla' for p in lobby.relayed_copy()), 2.0))

    def test_relay_toggle_off_declines_immediately_and_uses_relay(self):
        """When one Dragoon player has P2P toggled off (Relay mode), it replies DECLINE immediately,
        no ADDR/IP is ever sent, and all traffic flows over the relay."""
        lobby = self.track(RelayOnlyLobby(proto=2))
        stun = self.track(FakeStun())
        a = self.spawn(lobby, 'P2POn', p2p=True, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        b = self.spawn(lobby, 'RelayOnly', p2p=False, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        self.assertEqual(int(a.ask('p2p_enabled').split()[1]), 1)
        self.assertEqual(int(b.ask('p2p_enabled').split()[1]), 0)
        a.ask('rb_on 1')
        b.ask('rb_on 1')

        t0 = time.monotonic()
        a.ask(f'p2p_peer {b.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DECLINED, 3.0), NET_P2P_DECLINED, ''.join(a.log))
        self.assertLess(time.monotonic() - t0, 2.0, 'DECLINE should resolve immediately, not wait for timeout')
        # Zero ADDR (kind=3) packets ever sent by either side
        dp2p_kinds = [p[4][6] for p in lobby.relayed_copy() if len(p[4]) >= 8 and p[4][0] == 10 and p[4][1:5] == b'DP2P']
        self.assertIn(1, dp2p_kinds)
        self.assertIn(2, dp2p_kinds)
        self.assertNotIn(3, dp2p_kinds, 'ADDR (IP/port) must NEVER be sent when opponent is in Relay mode!')
        # Rollback messages still arrive cleanly via the relay
        a.ask(f'rb_send {b.ip} {b"via-relay".hex()}')
        got_b = []
        self.assertTrue(until(lambda: (got_b.extend(b.received()), any(d[4] == b'via-relay' for d in got_b))[-1], 2.0))
        self.assertEqual(self.rb_counts(b)[2], 0)   # in_direct == 0
        self.assertGreaterEqual(self.rb_counts(b)[3], 1)   # in_relayed >= 1

    def test_nat_traversal_and_symmetric_fallback(self):
        """Compatible NATs (symmetric + address-restricted cone, sequential symmetric + dual-STUN,
        symmetric + NAT-PMP) establish P2P; two random symmetric NATs cleanly fall back to relay."""
        # 1) Symmetric (2) + address-restricted cone (4): peer_learn makes it direct
        lobby1 = self.track(RelayOnlyLobby(proto=2))
        stun1 = self.track(FakeStun())
        a = self.spawn(lobby1, 'Sym', p2p=True, stun1=f'127.0.0.1:{stun1.port}', stun2='off', SSBU_NET_TEST_NAT='2')
        b = self.spawn(lobby1, 'Cone', p2p=True, stun1=f'127.0.0.1:{stun1.port}', stun2='off', SSBU_NET_TEST_NAT='4')
        a.ask(f'p2p_peer {b.ip}')
        b.ask(f'p2p_peer {a.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(a.log))
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(b.log))

        # 2) Sequential symmetric (3) + port-restricted cone (1) with dual STUN -> port guessing succeeds!
        lobby2 = self.track(RelayOnlyLobby(proto=2))
        s1, s2 = self.track(FakeStun()), self.track(FakeStun())
        c = self.spawn(lobby2, 'Seq', p2p=True, stun1=f'127.0.0.1:{s1.port}', stun2=f'127.0.0.1:{s2.port}', SSBU_NET_TEST_NAT='3')
        d = self.spawn(lobby2, 'PortCone', p2p=True, stun1=f'127.0.0.1:{s1.port}', stun2=f'127.0.0.1:{s2.port}', SSBU_NET_TEST_NAT='1')
        c.ask(f'p2p_peer {d.ip}')
        d.ask(f'p2p_peer {c.ip}')
        self.assertEqual(self.p2p_state(c, d.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(c.log))
        self.assertEqual(self.p2p_state(d, c.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(d.log))

        # 3) Symmetric (2) with NAT-PMP gateway + port-restricted cone (1) -> direct via mapped port!
        lobby3 = self.track(RelayOnlyLobby(proto=2))
        s3 = self.track(FakeStun())
        gw = self.track(FakeGateway())
        e = self.spawn(lobby3, 'SymPmp', p2p=True, stun1=f'127.0.0.1:{s3.port}', stun2='off',
                       SSBU_NET_TEST_NAT='2', SSBU_NET_TEST_GATEWAY=f'127.0.0.1:{gw.port}')
        f = self.spawn(lobby3, 'Cone3', p2p=True, stun1=f'127.0.0.1:{s3.port}', stun2='off', SSBU_NET_TEST_NAT='1')
        e.ask(f'p2p_peer {f.ip}')
        f.ask(f'p2p_peer {e.ip}')
        self.assertEqual(self.p2p_state(e, f.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(e.log))
        self.assertEqual(self.p2p_state(f, e.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(f.log))

        # 4) Two random symmetric NATs (2 + 2) without port mapping -> cleanly falls back to relay!
        lobby4 = self.track(RelayOnlyLobby(proto=2))
        s4 = self.track(FakeStun())
        g = self.spawn(lobby4, 'SymA', p2p=True, stun1=f'127.0.0.1:{s4.port}', stun2='off', SSBU_NET_TEST_NAT='2')
        h = self.spawn(lobby4, 'SymB', p2p=True, stun1=f'127.0.0.1:{s4.port}', stun2='off', SSBU_NET_TEST_NAT='2')
        g.ask('rb_on 1')
        h.ask('rb_on 1')
        g.ask(f'p2p_peer {h.ip}')
        h.ask(f'p2p_peer {g.ip}')
        self.assertEqual(self.p2p_state(g, h.ip, NET_P2P_RELAYED, 8.0), NET_P2P_RELAYED, ''.join(g.log))
        self.assertEqual(self.p2p_state(h, g.ip, NET_P2P_RELAYED, 8.0), NET_P2P_RELAYED, ''.join(h.log))
        g.ask(f'rb_send {h.ip} {b"fallback-after-sym".hex()}')
        got_h = []
        self.assertTrue(until(lambda: (got_h.extend(h.received()), any(x[4] == b'fallback-after-sym' for x in got_h))[-1], 2.0))
        self.assertEqual(self.rb_counts(h)[2], 0)
        self.assertGreaterEqual(self.rb_counts(h)[3], 1)

    def test_live_toggle_and_midmatch_block_fallback(self):
        """Toggling P2P -> Relay sends BYE for immediate relay fallback; toggling back to P2P
        re-establishes direct P2P without restart; mid-match direct block falls back cleanly."""
        lobby = self.track(RelayOnlyLobby(proto=2))
        stun = self.track(FakeStun())
        a = self.spawn(lobby, 'LiveA', p2p=True, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        b = self.spawn(lobby, 'LiveB', p2p=True, stun1=f'127.0.0.1:{stun.port}', stun2='off')
        a.ask('rb_on 1')
        b.ask('rb_on 1')
        a.ask(f'p2p_peer {b.ip}')
        b.ask(f'p2p_peer {a.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(a.log))
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(b.log))

        # Toggle A to Relay -> B receives BYE immediately and falls back to relay!
        a.ask('p2p_set 0')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_OFF, 1.0), NET_P2P_OFF)
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DECLINED, 2.0), NET_P2P_DECLINED, ''.join(b.log))
        lobby.clear_relayed()
        b.ask(f'rb_send {a.ip} {b"now-relayed".hex()}')
        got_a = []
        self.assertTrue(until(lambda: (got_a.extend(a.received()), any(x[4] == b'now-relayed' for x in got_a))[-1], 2.0))
        self.assertIn(b'now-relayed', [p[4] for p in lobby.relayed_copy()])

        # Toggle A back to P2P -> re-establishes direct P2P!
        a.ask('p2p_set 1')
        a.ask(f'p2p_peer {b.ip}')
        self.assertEqual(self.p2p_state(a, b.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(a.log))
        self.assertEqual(self.p2p_state(b, a.ip, NET_P2P_DIRECT, 6.0), NET_P2P_DIRECT, ''.join(b.log))

        # Mid-match direct block: c's direct path dies after 2 s -> falls back to relay
        lobby2 = self.track(RelayOnlyLobby(proto=2))
        s2 = self.track(FakeStun())
        c = self.spawn(lobby2, 'BlkA', p2p=True, stun1=f'127.0.0.1:{s2.port}', stun2='off', SSBU_NET_TEST_BLOCK='2.5')
        d = self.spawn(lobby2, 'BlkB', p2p=True, stun1=f'127.0.0.1:{s2.port}', stun2='off')
        c.ask('rb_on 1')
        d.ask('rb_on 1')
        c.ask(f'p2p_peer {d.ip}')
        d.ask(f'p2p_peer {c.ip}')
        self.assertEqual(self.p2p_state(c, d.ip, NET_P2P_DIRECT, 2.0), NET_P2P_DIRECT, ''.join(c.log))
        self.assertEqual(self.p2p_state(d, c.ip, NET_P2P_DIRECT, 2.0), NET_P2P_DIRECT, ''.join(d.log))
        self.assertEqual(self.p2p_state(d, c.ip, NET_P2P_RELAYED, 5.0), NET_P2P_RELAYED, ''.join(d.log))
        d.ask(f'rb_send {c.ip} {b"survived-block".hex()}')
        got_c = []
        self.assertTrue(until(lambda: (got_c.extend(c.received()), any(x[4] == b'survived-block' for x in got_c))[-1], 2.0))

    def test_full_rollback_relay_matchup_over_p2p_and_fallback(self):
        """End-to-end matchup through hle_rb_relay.c + hle_rb_link.c + hle_rb_net.c + net_relay.c
        (tools/dev/rbrelaytest.c): two Online-mode rollback peers match up over a relay-only lobby,
        upgrade to P2P during online_setup, complete RBN_MSG_HELLO and stream 180 frames of real
        RBN_MSG_PADS directly over T_DIRECT; then a second matchup with one peer in Relay mode
        completes the same 180-frame rollback fight cleanly over the relay."""
        import subprocess
        from test_net_client_v3 import ROOT
        rb_exe = os.path.join(self.folder, 'rbrelaytest.exe' if os.name == 'nt' else 'rbrelaytest')
        if not os.path.exists(rb_exe):
            if os.name == 'nt':
                import cc
                cmd = [cc.CLANG, '/nologo', '/O1', *cc.LINK_FLAGS, *cc.CFLAGS,
                       'tools/dev/rbrelaytest.c', 'runtime/hle_rb_relay.c', 'runtime/hle_rb_link.c', 'runtime/hle_rb_net.c',
                       '/Fe' + rb_exe, '/link', *cc.LINK_OPTIONS]
            else:
                cmd = ['clang', '-O1', '-w', '-I', 'runtime/macos/include', '-I', 'runtime/linux/include', '-I', 'runtime',
                       'tools/dev/rbrelaytest.c', 'runtime/hle_rb_relay.c', 'runtime/hle_rb_link.c', 'runtime/hle_rb_net.c',
                       'runtime/linux/win32.c', '-lpthread', '-o', rb_exe]
            r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

        def spawn_rb(lobby, name, p2p=None, stun1=None):
            env = dict(SSBU_NET_DIRECT='0')
            if p2p is not None:
                env['SSBU_NET_P2P'] = '1' if p2p else '0'
            if stun1 is not None:
                env['SSBU_ONLINE_STUN'] = stun1
                env['SSBU_ONLINE_STUN2'] = 'off'
            g = Game(rb_exe, f'127.0.0.1:{lobby.port}', protocol=2, name=name, **env)
            self.games.append(g)
            g.join()
            return g

        # 1) Both Dragoon (default P2P on) -> real HELLO + 180 frames of RBN_MSG_PADS directly over P2P!
        lobby = self.track(RelayOnlyLobby(proto=2))
        stun = self.track(FakeStun())
        p1 = spawn_rb(lobby, 'P1', stun1=f'127.0.0.1:{stun.port}')
        p2 = spawn_rb(lobby, 'P2', stun1=f'127.0.0.1:{stun.port}')
        self.assertEqual(p1.ask(f'online 0 {p2.ip}'), 'online 1 0')
        self.assertEqual(p2.ask(f'online 1 {p1.ip}'), 'online 1 1')
        # rbl_relay_online() automatically kicked off P2P side channel; wait until direct!
        self.assertEqual(p1.ask(f'p2p_state 1 {NET_P2P_DIRECT} 5'), f'p2p_state {NET_P2P_DIRECT}', ''.join(p1.log))
        self.assertEqual(p2.ask(f'p2p_state 0 {NET_P2P_DIRECT} 5'), f'p2p_state {NET_P2P_DIRECT}', ''.join(p2.log))

        # Clear lobby counter; run full RBN_MSG_HELLO + 180 frames of RBN_MSG_PADS simultaneously!
        lobby.clear_relayed()
        p1.send('hello 5')
        p2.send('hello 5')
        self.assertEqual(p1.answer(8.0), 'hello OK 0', ''.join(p1.log))
        self.assertEqual(p2.answer(8.0), 'hello OK 1', ''.join(p2.log))
        p1.send('pads 180 5')
        p2.send('pads 180 5')
        r1, r2 = p1.answer(8.0), p2.answer(8.0)
        self.assertTrue(r1.startswith('pads OK 180 0 '), f'P1: {r1}\n' + ''.join(p1.log))
        self.assertTrue(r2.startswith('pads OK 180 0 '), f'P2: {r2}\n' + ''.join(p2.log))
        # Every single HELLO + PADS packet went direct, ZERO touched the lobby relay!
        s1 = list(map(int, p1.ask('stats').split()[1:]))
        s2 = list(map(int, p2.ask('stats').split()[1:]))
        self.assertGreater(s1[2], 10, f'P1 expected in_direct > 10, got stats {s1}')
        self.assertGreater(s2[2], 10, f'P2 expected in_direct > 10, got stats {s2}')
        self.assertEqual(s1[3], 0, f'P1 expected in_relayed == 0, got stats {s1}')
        self.assertEqual(s2[3], 0, f'P2 expected in_relayed == 0, got stats {s2}')
        non_dp2p = [p for p in lobby.relayed_copy() if not (len(p[4]) >= 5 and p[4][0] == 10 and p[4][1:5] == b'DP2P')]
        self.assertEqual(len(non_dp2p), 0, f'Expected 0 relayed HELLO/PADS packets during fight, got {len(non_dp2p)}')

        # 2) Mixed matchup: P1 (P2P on) vs P2 (Relay only) -> falls back to relay cleanly for all 180 frames!
        lobby2 = self.track(RelayOnlyLobby(proto=2))
        q1 = spawn_rb(lobby2, 'Q1', p2p=True, stun1=f'127.0.0.1:{stun.port}')
        q2 = spawn_rb(lobby2, 'Q2', p2p=False, stun1=f'127.0.0.1:{stun.port}')
        self.assertEqual(q1.ask(f'online 0 {q2.ip}'), 'online 1 0')
        self.assertEqual(q2.ask(f'online 1 {q1.ip}'), 'online 1 1')
        self.assertEqual(q1.ask(f'p2p_state 1 {NET_P2P_DECLINED} 3'), f'p2p_state {NET_P2P_DECLINED}', ''.join(q1.log))
        q1.send('hello 5')
        q2.send('hello 5')
        self.assertEqual(q1.answer(8.0), 'hello OK 0', ''.join(q1.log))
        self.assertEqual(q2.answer(8.0), 'hello OK 1', ''.join(q2.log))
        q1.send('pads 180 5')
        q2.send('pads 180 5')
        self.assertTrue(q1.answer(8.0).startswith('pads OK 180 0 '))
        self.assertTrue(q2.answer(8.0).startswith('pads OK 180 0 '))
        sq1 = list(map(int, q1.ask('stats').split()[1:]))
        sq2 = list(map(int, q2.ask('stats').split()[1:]))
        self.assertEqual(sq1[2], 0)   # in_direct == 0
        self.assertEqual(sq2[2], 0)   # in_direct == 0
        self.assertGreater(sq1[3], 10)   # in_relayed > 10
        self.assertGreater(sq2[3], 10)   # in_relayed > 10


if __name__ == '__main__':
    unittest.main()
