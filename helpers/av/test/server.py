"""A stand-in for Discord's voice servers: gateway, media relay and MLS delivery, on this machine."""
import asyncio, base64, hashlib, json, os, random, socket, struct, threading, time, traceback
from crypt import Cipher
from mls import ExternalSender, split_commit

def deaf_to_resets(s):
    """On Windows a packet to somebody who has just hung up makes the next read fail, and asyncio then never reads again:
    nobody who comes later would find the media line."""
    if os.name != "nt": return
    import ctypes
    from ctypes import wintypes
    ws = ctypes.WinDLL("ws2_32", use_last_error=True)
    off, done = wintypes.DWORD(0), wintypes.DWORD(0)
    if ws.WSAIoctl(ctypes.c_size_t(s.fileno()), wintypes.DWORD(0x9800000C), ctypes.byref(off), 4, None, 0, ctypes.byref(done), None, None):
        raise OSError("SIO_UDP_CONNRESET: %d" % ctypes.get_last_error())


MODES = ["aead_aes256_gcm_rtpsize", "aead_xchacha20_poly1305_rtpsize"]

class Conn:
    ssrcs = 1000

    def __init__(self, server, room, user, session):
        self.server, self.room, self.user, self.session = server, room, user, session
        Conn.ssrcs += 100
        self.ssrc = Conn.ssrcs
        self.key = os.urandom(32)
        self.addr = self.cipher = self.writer = None
        self.number, self.sent = -1, []
        self.up = False
        self.speaking, self.video, self.wants = [], None, {}
        self.said_video = []
        self.package, self.ready = None, set()
        self.beats, self.resumes, self.invalids = [], 0, 0
        self.stats = {}           # what we got of each of its streams
        self.rtcp = []            # (type, format) of all RTCP it sent
        self.audio = []           # (time received, sequence, timestamp, extension, payload)
        self.cache = {}

    def text(self, op, d, numbered=True):
        m = {"op": op, "d": d}
        if numbered:
            self.number += 1
            m["seq"] = self.number
        self._send(1, json.dumps(m).encode(), numbered)

    def binary(self, op, data):
        self.number += 1
        self._send(2, struct.pack(">HB", self.number, op) + data, True)

    def _send(self, kind, data, keep):
        if keep:
            self.sent.append((self.number, kind, data))
        if self.writer:
            self.server.frame(self.writer, kind, data)

class Room:
    """One call: who is in it, and its MLS group."""
    def __init__(self, server, name, group):
        self.server, self.name = server, name
        self.conns = {}
        self.sender = ExternalSender(group)
        self.version, self.next_version = server.dave, None
        self.epoch, self.leaves = 0, []      # the group: a user or None for each leaf
        self.changes = []                    # waiting for their turn
        self.round = None                    # proposals that await a commit
        self.transition = 0
        self.waiting = {}                    # transition: users not yet ready
        self.log = []

    def others(self, c):
        return [x for x in self.conns.values() if x is not c and x.up]

    def new_group(self):
        self.epoch, self.leaves, self.changes, self.round = 0, [], [], None
        for c in self.conns.values():
            c.package = None

    def gone(self, user):
        """Of those asked to commit; with nobody left who could, everyone starts a new group."""
        r = self.round
        if r and r["kind"] == "next" and user in r["to"]:
            r["to"].remove(user)
            if not r["to"]:
                self.log.append(("anew",))
                self.upgrade()

    def left(self, user):
        self.gone(user)
        if user in self.leaves:
            self.changes = [x for x in self.changes if x[1] != user] + [("remove", user)]
        else:
            self.changes = [x for x in self.changes if x[1] != user]
        self.step()

    def got_package(self, c, package):
        c.package = package
        self.changes = [x for x in self.changes if x[1] != c.user]
        self.changes.append(("add", c.user))      # whoever is in it already is removed first
        self.log.append(("package", c.user))
        self.gone(c.user)
        self.step()

    def step(self):
        """Starts the next round of proposals if none is under way."""
        if self.round or not self.changes or not self.version:
            return
        members = [u for u in self.leaves if u in self.conns]
        if not self.leaves:
            pending = [u for k, u in self.changes if k == "add" and u in self.conns]
            if len(pending) < 2:
                return
            self.changes = []
            self.round = {"kind": "first", "added": pending}
            for u in pending:
                m, _ = self.sender.propose(0, [("add", self.conns[x].package) for x in pending if x != u])
                self.conns[u].binary(27, m)
            return
        out, added, removed = [], [], []
        for kind, u in self.changes:
            if u in self.leaves:
                out.append(("remove", self.leaves.index(u)))
                removed.append(u)
            if kind == "add" and u in self.conns:
                out.append(("add", self.conns[u].package))
                added.append(u)
        self.changes = []
        if not out: return
        if not members or all(u in removed for u in members):  # nobody is left to commit
            self.epoch, self.leaves = 0, []
            for u in added: self.changes.append(("add", u))
            return self.step()
        to = [u for u in members if u not in removed]
        self.round = {"kind": "next", "added": added, "removed": removed, "to": to}
        if self.server.revoke_first and added:
            # Proposed, taken back, and proposed once more.
            m, refs = self.sender.propose(self.epoch, out)
            for u in to:
                self.conns[u].binary(27, m)
                self.conns[u].binary(27, self.sender.revoke(refs))
        m, _ = self.sender.propose(self.epoch, out)
        self.round["message"] = m
        for u in to:
            self.conns[u].binary(27, m)

    def got_commit(self, c, data):
        epoch, leaf, commit, welcome = split_commit(data)
        r = self.round
        if not r or epoch != self.epoch:
            self.log.append(("late commit", c.user, epoch))
            return
        if self.server.revoke_first and r["kind"] == "next" and not r.get("skipped", {}).get(c.user):
            r.setdefault("skipped", {})[c.user] = True  # that one was for the proposals taken back
            return
        self.round = None
        self.epoch += 1
        self.transition += 1
        t = self.transition
        if r["kind"] == "first":
            self.leaves = [c.user] + [u for u in r["added"] if u != c.user]
            old, new = [c.user], self.leaves[1:]
        else:
            for u in r["removed"]:
                self.leaves[self.leaves.index(u)] = None
            for u in r["added"]:
                if None in self.leaves: self.leaves[self.leaves.index(None)] = u
                else: self.leaves.append(u)
            while self.leaves and self.leaves[-1] is None: self.leaves.pop()
            old, new = r["to"], r["added"]
        self.log.append(("epoch", self.epoch, list(self.leaves)))
        self.waiting[t] = {u for u in old + new if u in self.conns}
        for u in old:
            if u in self.conns:
                bad = self.server.spoil == u
                if bad: self.server.spoil = None
                self.conns[u].binary(29, struct.pack(">H", t) + (commit[:-3] + b"\0\0\0" if bad else commit))
        for u in new:
            if u in self.conns:
                bad = self.server.spoil == u
                if bad: self.server.spoil = None
                self.conns[u].binary(30, struct.pack(">H", t) + (welcome[:-9] + bytes(9) if bad else welcome))
        self.server.loop.call_later(2, self.execute, t)
        self.step()

    def is_ready(self, c, t):
        c.ready.add(t)
        w = self.waiting.get(t)
        if w is not None:
            w.discard(c.user)
            if not w: self.execute(t)

    def execute(self, t):
        if self.waiting.pop(t, None) is None: return
        if self.next_version is not None and self.next_version[0] <= t:
            self.version, self.next_version = self.next_version[1], None
        for c in self.conns.values():
            c.text(22, {"transition_id": t})
        self.log.append(("execute", t))

    def downgrade(self):
        self.transition += 1
        t = self.transition
        self.waiting[t] = set(self.conns)
        self.next_version = (t, 0)
        for c in self.conns.values(): c.text(21, {"protocol_version": 0, "transition_id": t})

    def upgrade(self):
        self.new_group()
        self.version = 1
        for c in self.conns.values():
            c.binary(25, self.sender.package)
            c.text(24, {"protocol_version": 1, "epoch": 1, "transition_id": self.transition + 1})

class Server(asyncio.DatagramProtocol):
    def __init__(self, dave=1, modes=MODES, beat=2000):
        self.dave, self.modes, self.beat = dave, modes, beat
        self.revoke_first, self.spoil = False, None
        self.loss, self.reorder = 0.0, 0.0
        self.refuse = None       # a close code for every identify
        self.silent = False      # take connections and say nothing
        self.rooms, self.sessions = {}, {}
        self.groups = {}         # of streams, whose group is not the channel
        self.seen, self.bad_packets, self.identified = [], 0, []
        self.random = random.Random(5)
        self.loop = asyncio.new_event_loop()
        threading.Thread(target=self.loop.run_forever, daemon=True).start()
        self.call(self._start())

    def call(self, what, timeout=5):
        """Runs a coroutine or function on the server's thread."""
        if asyncio.iscoroutine(what): f = what
        else:
            async def run(): return what()
            f = run()
        return asyncio.run_coroutine_threadsafe(f, self.loop).result(timeout)

    async def _start(self):
        s = await asyncio.start_server(self._client, "127.0.0.1", 0)
        self.endpoint = "ws://127.0.0.1:%d" % s.sockets[0].getsockname()[1]
        line = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        line.setblocking(False); line.bind(("127.0.0.1", 0)); deaf_to_resets(line)
        self.udp, _ = await self.loop.create_datagram_endpoint(lambda: self, sock=line)
        self.port = self.udp.get_extra_info("sockname")[1]
        self.loop.create_task(self._reports())

    # ---- WebSocket

    @staticmethod
    def frame(w, kind, data):
        n = len(data)
        head = bytes([0x80 | kind]) + (bytes([n]) if n < 126 else struct.pack(">BH", 126, n) if n < 65536 else struct.pack(">BQ", 127, n))
        try: w.write(head + data)
        except Exception: pass

    async def _client(self, r, w):
        conn = None
        try:
            head = (await r.readuntil(b"\r\n\r\n")).decode()
            self.seen.append(head.split("\r\n")[0])
            key = [l.split(":", 1)[1].strip() for l in head.split("\r\n") if l.lower().startswith("sec-websocket-key")][0]
            accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
            w.write(f"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {accept}\r\n\r\n".encode())
            if self.silent:
                await r.read(1 << 16)
                return
            self.frame(w, 1, json.dumps({"op": 8, "d": {"v": 9, "heartbeat_interval": self.beat}}).encode())
            while True:
                a, b = await r.readexactly(2)
                n = b & 127
                if n == 126: n = struct.unpack(">H", await r.readexactly(2))[0]
                elif n == 127: n = struct.unpack(">Q", await r.readexactly(8))[0]
                mask = await r.readexactly(4)
                data = bytes(x ^ mask[i & 3] for i, x in enumerate(await r.readexactly(n)))
                kind = a & 15
                if kind == 8:
                    if conn and conn.writer is w: self._leave(conn)
                    break
                if kind == 9: self.frame(w, 10, data)
                elif kind == 1:
                    m = json.loads(data)
                    if m["op"] in (0, 7): conn = self._hello(m["op"], m["d"], w)
                    elif conn: self._command(conn, m["op"], m["d"])
                    if conn is None: break
                elif kind == 2 and conn: self._mls(conn, data[0], data[1:])
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            pass
        except Exception:                 # we got something odd, or are at fault ourselves
            traceback.print_exc()
        finally:
            if conn and conn.writer is w: conn.writer = None
            try: w.close()
            except Exception: pass

    def _close(self, w, code):
        self.frame(w, 8, struct.pack(">H", code))
        self.loop.call_later(0.05, w.close)

    def _hello(self, op, d, w):
        if self.refuse:
            self._close(w, self.refuse)
            return None
        if op == 7:
            c = self.sessions.get((d["server_id"], d["session_id"]))
            if not c or c.room.conns.get(c.user) is not c:
                self._close(w, 4006)
                return None
            c.writer = w
            c.resumes += 1
            self.frame(w, 1, b'{"op":9,"d":null}')
            for number, kind, data in c.sent:
                if number > d["seq_ack"]: self.frame(w, kind, data)
            return c
        assert d["max_dave_protocol_version"] >= 1 and d["token"] == "tok-" + d["user_id"], d
        self.identified.append(d)
        room = self.rooms.get(d["server_id"])
        if not room: room = self.rooms[d["server_id"]] = Room(self, d["server_id"], self.groups.get(d["server_id"], int(d["channel_id"])))
        if d["user_id"] in room.conns: self._leave(room.conns[d["user_id"]])
        c = Conn(self, room, d["user_id"], d["session_id"])
        c.writer = w
        c.streams = [{"type": "video", "ssrc": c.ssrc + 1, "rtx_ssrc": c.ssrc + 2, "rid": s["rid"], "quality": s["quality"], "active": False}
                     for s in d.get("streams", [])]
        room.conns[c.user] = self.sessions[(room.name, c.session)] = c
        c.text(2, {"ssrc": c.ssrc, "ip": "127.0.0.1", "port": self.port, "modes": self.modes, "experiments": [], "streams": c.streams}, False)
        return c

    def _leave(self, c):
        if c.room.conns.get(c.user) is not c: return
        del c.room.conns[c.user]
        for o in c.room.conns.values(): o.text(13, {"user_id": c.user})
        c.room.left(c.user)

    def _command(self, c, op, d):
        room = c.room
        if op == 3:
            c.beats.append(d)
            c.text(6, {"t": d["t"]}, False)
        elif op == 1:
            c.codecs = {x["name"]: x for x in d["codecs"]}
            c.mode = d["data"]["mode"]
            c.cipher = Cipher(c.mode, c.key)
            c.addr = (d["data"]["address"], d["data"]["port"])
            c.up = True
            if room.version: c.binary(25, room.sender.package)
            c.text(4, {"audio_codec": "opus", "video_codec": "H264", "media_session_id": "m", "mode": c.mode,
                       "secret_key": list(c.key), "dave_protocol_version": room.version}, False)
            c.text(11, {"user_ids": [o.user for o in room.conns.values() if o is not c]})
            for o in room.others(c):
                o.text(11, {"user_ids": [c.user]})
                if o.speaking: c.text(5, {"user_id": o.user, "ssrc": o.ssrc, "speaking": o.speaking[-1]})
                if o.video and o.video["streams"]: c.text(12, {"user_id": o.user, **{k: v for k, v in o.video.items() if k != "rtx_ssrc"}})
        elif op == 5:
            c.speaking.append(d["speaking"])
            for o in room.others(c): o.text(5, {"user_id": c.user, "ssrc": c.ssrc, "speaking": d["speaking"]})
        elif op == 12:
            c.video = d
            c.said_video.append(d)
            for o in room.others(c): o.text(12, {"user_id": c.user, **{k: v for k, v in d.items() if k != "rtx_ssrc"}})
            self._wants(room)
        elif op == 15:
            c.wants = d
            self._wants(room)
        elif op == 23: room.is_ready(c, d["transition_id"])
        elif op == 31:
            c.invalids += 1
        elif op == 32: self.seen.append("no route")

    def _wants(self, room):
        for c in room.conns.values():
            if not c.video or not c.video["streams"]: continue
            s = str(c.ssrc + 1)
            q = max([o.wants.get(s, o.wants.get("any", 100)) for o in room.others(c)] or [0])
            if getattr(c, "told", None) != q:
                c.told = q
                c.text(15, {s: q, "any": q})

    def _mls(self, c, op, data):
        if op == 26: c.room.got_package(c, data)
        elif op == 28: c.room.got_commit(c, data)

    # ---- media

    def datagram_received(self, p, addr):
        if len(p) == 74 and p[:4] == b"\0\1\0\x46":
            return self.udp.sendto(b"\0\2\0\x46" + p[4:8] + addr[0].encode().ljust(64, b"\0") + struct.pack(">H", addr[1]), addr)
        if len(p) == 8 and p[:4] == b"\x13\x37\xca\xfe":
            return self.udp.sendto(b"\x13\x37\xf0\x0d" + p[4:], addr)
        c = next((c for r in self.rooms.values() for c in r.conns.values() if c.addr == addr), None)
        if not c or len(p) < 12: return
        if 192 <= p[1] <= 223:
            body = c.cipher.open(p, 8)
            if body is None: self.bad_packets += 1
            else: self._rtcp(c, p[:8] + body)
            return
        clear = 12 + 4 * (p[0] & 15) + (4 if p[0] & 16 else 0)
        body = c.cipher.open(p, clear)
        if body is None:
            self.bad_packets += 1
            return
        if self.loss and self.random.random() < self.loss: return
        kind, seq, ts, ssrc = p[1] & 127, *struct.unpack_from(">HII", p, 2)
        ext = 4 * struct.unpack_from(">H", p, 14)[0] if p[0] & 16 else 0
        if kind == 120: c.audio.append((time.monotonic(), seq, ts, body[:ext], body[ext:]))
        else:
            if ssrc == c.ssrc + 2:   # sent again: put back as it was
                seq = struct.unpack_from(">H", body, ext)[0]
                p = p[:1] + bytes([p[1] & 128 | 103]) + struct.pack(">HII", seq, ts, c.ssrc + 1) + p[12:]
                body = body[:ext] + body[ext + 2:]
                ssrc = c.ssrc + 1
                c.repaired = getattr(c, "repaired", 0) + 1
            c.cache[seq] = (p[:clear], body, ext)
            if len(c.cache) > 3000: del c.cache[next(iter(c.cache))]
        s = c.stats.setdefault(ssrc, {"first": seq, "last": seq, "got": 0, "frames": 0, "before": (0, 0), "have": set()})
        s["got"] += 1
        if kind != 120 and p[1] & 128: s["frames"] += 1
        s["have"].add(seq)
        if kind != 120 and (seq - s["last"]) & 0xFFFF in range(2, 200):
            gone = [(s["last"] + 1 + i) & 0xFFFF for i in range(((seq - s["last"]) & 0xFFFF) - 1)]
            self.loop.call_later(0.02, self._nack, c, ssrc, gone, 3)
        if (seq - s["last"]) & 0xFFFF < 0x8000: s["last"] = seq
        self._relay(c, p[:clear], body, ssrc)

    def _nack(self, c, ssrc, gone, tries):
        have = c.stats.get(ssrc, {}).get("have", set())
        gone = [g for g in gone if g not in have]
        if not gone or not c.addr or tries == 0: return
        b = b"".join(struct.pack(">HH", g, 0) for g in gone)
        self._send(c, struct.pack(">BBHI", 0x81, 205, 2 + len(gone), 1), struct.pack(">I", ssrc) + b)
        self.loop.call_later(0.06, self._nack, c, ssrc, gone, tries - 1)

    def _send(self, c, clear, body):
        if c.addr: self.udp.sendto(c.cipher.seal(clear, body), c.addr)

    def _relay(self, c, clear, body, ssrc):
        for o in c.room.others(c):
            # As Discord does it: "any" is for voices as well, not for pictures alone.
            if not o.wants.get(str(ssrc), o.wants.get("any", 100)): continue
            if self.loss and self.random.random() < self.loss: continue
            if self.reorder and self.random.random() < self.reorder:
                self.loop.call_later(self.random.uniform(0.005, 0.035), self._send, o, clear, body)
            else: self._send(o, clear, body)

    def _rtcp(self, c, p):
        while len(p) >= 8:
            size = 4 * (struct.unpack_from(">H", p, 2)[0] + 1)
            kind, fmt = p[1], p[0] & 31
            c.rtcp.append((kind, fmt))
            if kind in (205, 206) and fmt == 1:
                media = struct.unpack_from(">I", p, 8)[0]
                who = next((o for o in c.room.conns.values() if o.ssrc + 1 == media), None)
                if who and kind == 206: self._send(who, struct.pack(">BBHI", 0x81, 206, 2, 1), struct.pack(">I", media))
                elif who:
                    for i in range(12, size, 4):
                        first, mask = struct.unpack_from(">HH", p, i)
                        for seq in [first] + [(first + 1 + k) & 0xFFFF for k in range(16) if mask >> k & 1]:
                            if seq in who.cache and self.random.random() >= self.loss:
                                clear, body, ext = who.cache[seq]
                                who.rtx = getattr(who, "rtx", 0) + 1
                                h = clear[:1] + bytes([clear[1] & 128 | 104]) + struct.pack(">HII", who.rtx & 0xFFFF, struct.unpack_from(">I", clear, 4)[0], media + 1) + clear[12:]
                                self._send(c, h, body[:ext] + struct.pack(">H", seq) + body[ext:])
            p = p[size:]

    async def _reports(self):
        while True:
            await asyncio.sleep(1)
            for room in list(self.rooms.values()):
                for c in room.conns.values():
                    if not c.up: continue
                    for ssrc, s in c.stats.items():
                        expected = ((s["last"] - s["first"]) & 0xFFFF) + 1
                        e, g = expected - s["before"][0], s["got"] - s["before"][1]
                        s["before"] = (expected, s["got"])
                        lost = max(0, min(255, (e - g) * 256 // e)) if e > 0 else 0
                        self._send(c, struct.pack(">BBHI", 0x81, 201, 7, 1), struct.pack(">IIIIII", ssrc, lost << 24, s["last"], 0, 0, 0))

    # ---- for the tests

    def conn(self, room, user): return self.rooms[room].conns[user]
    def kick(self, room, user, code):
        def go():
            c = self.conn(room, user)
            self._close(c.writer, code)
            c.writer = None
            self._leave(c)
        self.call(go)
    def cut(self, room, user, forget=False):
        def go():
            c = self.conn(room, user)
            w, c.writer = c.writer, None
            w.transport.abort()
            if forget: self._leave(c)
        self.call(go)
