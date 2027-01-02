#!/usr/bin/env python3
"""A Discord small enough to test bludcord against: gateway, REST, pictures and sign-in by phone.

    tools/fake_discord.py PORT LOG

Every request and every gateway message it gets is written to LOG, one JSON object a line.
POST /control tells it to do something: {"say": "text"}, {"do": "drop" | "reconnect" | "typing" | "scan"},
{"event": "KIND", "d": {…}}, which goes to the program as it is.
Only the standard library is used, and `openssl` for the phone's side of the sign-in.
"""
import socket, base64, hashlib, json, os, socketserver, struct, subprocess, sys, tempfile, threading, time, zlib
from http.server import BaseHTTPRequestHandler
from urllib.parse import unquote

EPOCH = 1420070400000
TOKEN = "test-token"
BOT_USER = {"id": "1000009", "username": "drip", "global_name": "Drip", "discriminator": "0", "avatar": None, "bot": True}
COMMANDS = {"applications": [{"id": "900", "name": "Drip", "icon": None, "bot_id": "1000009"}, {"id": "910", "name": "Five Letters", "icon": "five"}], "application_commands": [
    {"id": "901", "application_id": "900", "version": "1", "type": 1, "name": "ask", "description": "Asks around", "options": [
        {"type": 3, "name": "what", "description": "What to ask", "required": True, "autocomplete": True}, {"type": 4, "name": "times", "description": "How often"}]},
    {"id": "902", "application_id": "900", "version": "1", "type": 1, "name": "ping", "description": "Says pong"},
    {"id": "904", "application_id": "900", "version": "1", "type": 1, "name": "leihen", "name_default": "lend", "description": "Lends a tool", "options": [
        {"type": 6, "name": "who", "description": "Who gets it", "required": True}, {"type": 3, "name": "tool", "description": "Which one", "required": True, "choices": [{"name": "Hammer", "value": "h"}, {"name": "Saw", "value": "s"}]},
        {"type": 4, "name": "days", "description": "For how long", "min_value": 1, "max_value": 14}, {"type": 5, "name": "quietly", "description": "Tell nobody"}]},
    {"id": "905", "application_id": "900", "version": "1", "type": 1, "name": "close-shop", "description": "Not for everyone", "default_member_permissions": "0"},
    {"id": "911", "application_id": "910", "version": "1", "type": 4, "handler": 2, "name": "letters", "description": "Guess the word"},
    {"id": "903", "application_id": "900", "version": "1", "type": 3, "name": "Keep it"}]}
# What came with the user's own account.
OWN_COMMANDS = {"applications": [{"id": "920", "name": "Pocket", "icon": None}], "application_commands": [
    {"id": "921", "application_id": "920", "version": "1", "type": 1, "name": "note", "description": "Keeps a note", "contexts": [0, 1, 2], "integration_types": [1]}]}
# Everything newer that a bot can build a message of.
BUILT = [{"type": 17, "accent_color": 0x3E8FB0, "components": [
    {"type": 10, "content": "## Tools to lend"},
    {"type": 24, "items": [
        {"label": "House rules", "description": "Read them before you take anything home", "components": [{"type": 10, "content": "Bring it back **clean**."}, {"type": 9, "components": [{"type": 10, "content": "You have read them?"}], "accessory": {"type": 2, "style": 1, "label": "Yes", "custom_id": "read"}}]},
        {"label": "Opening hours", "expanded": True, "components": [{"type": 10, "content": "Every day but Monday"}]}]},
    {"type": 1, "components": [{"type": 2, "style": 1, "label": "Lend", "custom_id": "more"}, {"type": 2, "style": 2, "label": "Later", "custom_id": "later"}, {"type": 2, "style": 3, "label": "Give back", "custom_id": "back"}, {"type": 2, "style": 4, "label": "Lost it", "custom_id": "lost"},
                               {"type": 25, "groups": [{"label": "This list", "components": [{"type": 26, "custom_id": "pin", "label": "Keep it at the top", "description": "For everyone here"}, {"type": 26, "custom_id": "bin", "label": "Throw it away", "style": 2}]},
                                                       {"components": [{"type": 26, "style": 3, "url": "https://example.com/tools", "label": "On the web"}, {"type": 26, "custom_id": "no", "label": "Not today", "disabled": True}]}]}]}]},
    {"type": 1, "components": [{"type": 5, "custom_id": "keeper", "placeholder": "Who keeps the key", "default_values": [{"id": "1000002", "type": "user"}]}]},
    {"type": 99, "components": []}]
BROUGHT = [{"type": 18, "label": "A picture of it", "description": "So that we know it again", "component": {"type": 19, "custom_id": "photo", "max_values": 2, "file_types": ["image"]}},
           {"type": 18, "label": "Its colour", "component": {"type": 28, "custom_id": "colour", "required": False, "default": 0x57F287}},
           {"type": 18, "label": "In a few words", "component": {"type": 4, "custom_id": "words", "style": 1, "min_length": 3, "max_length": 40}},
           {"type": 18, "label": "How was it", "component": {"type": 3, "custom_id": "how", "options": [{"label": "Sharp", "value": "good"}, {"label": "Blunt", "value": "bad"}]}}]
lock = threading.RLock()
log_file = None
sockets = []          # open gateway connections
channels = {}         # id -> messages, oldest first
limited = set()
slow = {}             # channel -> [seconds of slow mode, when the next message may come]
retry_at = {}
counter = [0]


def log(**k):
    with lock:
        log_file.write(json.dumps(k) + "\n")
        log_file.flush()


def new_id(at=None):
    with lock:
        counter[0] += 1
        return str((int((at or time.time()) * 1000) - EPOCH) << 22 | counter[0] & 0xFFF)


def user(n, name, shown):
    return {"id": str(n), "username": name, "global_name": shown, "discriminator": "0", "avatar": f"a{n}"}


ME, ANA, BEN = user(1000001, "me", "Me"), user(1000002, "ana", "Ana 🌱"), user(1000003, "ben", "Ben")
GUILD, GENERAL, PICS, FORUM, DM = "2000", "2001", "2002", "2003", "3001"
# One wears the tag of the server, one has put it away.
ANA["primary_guild"] = {"identity_guild_id": GUILD, "identity_enabled": True, "tag": "DRIP", "badge": "b1"}
BEN["primary_guild"] = {"identity_guild_id": GUILD, "identity_enabled": False, "tag": "DRIP", "badge": "b1"}


def message(channel, who, text, at=None, **k):
    stamp = at or time.time()
    m = {"id": new_id(at), "channel_id": channel, "type": 0, "content": text, "author": who, "attachments": [], "embeds": [],
         "mentions": [], "mention_roles": [], "mention_everyone": False, "pinned": False,
         "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S.000000+00:00", time.gmtime(stamp)), "edited_timestamp": None}
    if channel != DM and channel not in ASKS:
        m["guild_id"] = GUILD
    m.update(k)
    return m


def fill():
    now = time.time()
    channels[GENERAL] = [message(GENERAL, [ANA, BEN][i // 3 % 2], f"message number {i}", now - 86400 + i * 60) for i in range(120)]
    pic = {"id": "77", "filename": "hill.png", "size": 1234, "width": 640, "height": 400, "content_type": "image/png",
           "url": f"{BASE}/cdn/attachments/1/77/hill.png", "proxy_url": f"{BASE}/cdn/attachments/1/77/hill.png"}
    channels[PICS] = [message(PICS, ANA, "a hill", now - 500, attachments=[pic])]
    channels[DM] = [message(DM, ANA, "hi there", now - 300)]
    for i, (u, _) in ASKS.items():
        channels[i] = [message(i, u, f"hello from {u['username']}", now - 900)]


def film(name):
    """A moving test card of 8 seconds with a clock in it, as the kind of file the name says."""
    made = os.path.join(tempfile.gettempdir(), f"bludcord-fake-{os.getpid()}-{name}")
    with lock:
        if not os.path.exists(made):
            more = {".mp4": ["-pix_fmt", "yuv420p"], "webp": ["-t", "4", "-c:v", "libwebp_anim", "-loop", "0"]}.get(name[-4:], [])
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=320x200:rate=20:duration=8"] + more + [made], check=True)
        data = open(made, "rb").read()
        os.unlink(made)
    return data


def crowd():
    """With FAKE_BIG set, the many servers of a busy account."""
    if "newer" in sys.argv:
        # The server of the Blood language, which bludcord knows by its number.
        g = "1585068616708128942"
        return [{"id": g, "name": "Blood", "icon": None, "owner_id": ANA["id"], "member_count": 2, "roles": [{"id": g, "name": "@everyone", "permissions": str(1 << 10), "position": 0, "color": 0, "hoist": False, "mentionable": False}],
                 "channels": [{"id": "2901", "type": 0, "name": "compiler", "position": 0, "permission_overwrites": [], "last_message_id": None}],
                 "members": [{"user": ME, "roles": []}], "emojis": [], "presences": [], "voice_states": [], "threads": []}]
    if not os.environ.get("FAKE_BIG"):
        return []
    return [{"id": str(g), "name": f"Server {g}", "icon": None, "owner_id": ANA["id"], "member_count": 5000,
             "roles": [{"id": str(g), "name": "@everyone", "permissions": str(1 << 10 | 1 << 11), "position": 0, "color": 0, "hoist": False, "mentionable": False}]
                      + [{"id": str(g + 500 + r), "name": f"role {r}", "permissions": "0", "position": r, "color": r * 999, "hoist": False, "mentionable": False} for r in range(60)],
             "channels": [{"id": str(g + c), "type": 0, "name": f"channel-{c}", "position": c, "permission_overwrites": [], "last_message_id": new_id()} for c in range(1, 101)],
             "members": [{"user": ME, "roles": []}], "emojis": [{"id": str(g + 700 + e), "name": f"emo_{e}", "animated": False} for e in range(100)],
             "presences": [], "voice_states": [], "threads": []} for g in range(10_000_000, 10_150_000, 1000)]


def ready():
    overwrite = []
    ch = lambda i, t, name, pos, **k: {"id": i, "type": t, "name": name, "position": pos, "permission_overwrites": overwrite,
                                       "last_message_id": channels[i][-1]["id"] if channels.get(i) else None, **k}
    return {"v": 9, "session_id": "s1", "sessions": [{"session_id": "s1", "client_info": {"client": "web"}}], "resume_gateway_url": f"{WS}/gateway", "user": ME,
            "guilds": [{"id": GUILD, "name": "Test Hall", "icon": "i1", "owner_id": ME["id"] if KEEPER else ANA["id"], "member_count": 3,
                        "roles": [{"id": GUILD, "name": "@everyone", "permissions": str(((1 << 21 | 1 << 20 | 1 << 9) if CALLS else 0) | ((1 << 46) if CALLS or VOICE_MESSAGES else 0) | 1 << 49 | 1 << 38 | 1 << 31 | 1 << 10 | 1 << 11 | 1 << 6 | 1 << 15 | 1 << 16), "position": 0, "color": 0, "hoist": False, "mentionable": False},
                                  {"id": "2100", "name": "Hosts", "permissions": "0", "position": 2, "color": 0x3E8FB0, "hoist": True, "mentionable": True}],
                        "channels": [ch(GENERAL, 0, "general", 0, topic="Talk"), ch(PICS, 0, "pictures", 1), ch(FORUM, 15, "questions", 2)] + ([ch("2004", 2, "Stairwell", 3)] if CALLS else []),
                        "members": [{"user": ME, "roles": []}, {"user": ANA, "roles": ["2100"]}], "emojis": [], "presences": [], "voice_states": [], "threads": []}] + crowd(),
            "private_channels": [ch(DM, 1, "", 0, recipients=[ANA])] + [ch(i, 1, "", 0, recipients=[u], **k) for i, (u, k) in ASKS.items()],
            "read_state": [{"id": GENERAL, "last_message_id": channels[GENERAL][99]["id"], "mention_count": 0}],
            "relationships": [{"id": ANA["id"], "type": 1, "user": ANA}], "presences": [{"user": {"id": ANA["id"]}, "status": "online", "activities": []}]}


NEW_TOKEN = "test-token-2"


def props_of(header):
    if not header:
        return None
    try:
        return json.loads(base64.b64decode(header))
    except ValueError:
        return "broken"


def dehydrated(r, two):
    """READY as Discord sends it to a client with DEDUPE_USER_OBJECTS, and with PRIORITIZED_READY_PAYLOAD
    in two parts, the second carrying who is online."""
    r = json.loads(json.dumps(r))
    users = {}
    keep = lambda u: users.setdefault(u["id"], u)["id"]
    merged = []
    for g in r["guilds"]:
        merged.append([{**{k: v for k, v in m.items() if k != "user"}, "user_id": keep(m["user"])} for m in g.pop("members", [])])
    for c in r["private_channels"]:
        c["recipient_ids"] = [keep(u) for u in c.pop("recipients", [])]
    for b in r["relationships"]:
        b["user_id"] = keep(b.pop("user"))
    r["users"] = list(users.values())
    later = None
    if two:
        friends = [{**{k: v for k, v in p.items() if k != "user"}, "user_id": p["user"]["id"]} for p in r.pop("presences", [])]
        guild_seen = [[{**{k: v for k, v in p.items() if k != "user"}, "user_id": p["user"]["id"]} for p in g.pop("presences", [])] for g in r["guilds"]]
        later = {"merged_presences": {"friends": friends, "guilds": guild_seen}, "merged_members": [[m for m in ms if m["user_id"] != ME["id"]] for ms in merged],
                 "guilds": [{"id": g["id"], "voice_states": g.pop("voice_states", []), "embedded_activities": []} for g in r["guilds"]], "lazy_private_channels": []}
        merged = [[m for m in ms if m["user_id"] == ME["id"]] for ms in merged]
    r["merged_members"] = merged
    return r, later


def png(w, h, seed):
    """A gradient, so that a picture is told from an empty place."""
    r = hashlib.sha256(seed.encode()).digest()
    rows = b"".join(b"\0" + b"".join(bytes(((r[0] + x) & 255, (r[1] + y) & 255, r[2])) for x in range(w)) for y in range(h))
    part = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(rows)) + part(b"IEND", b"")


def moving_png():
    """A sticker of two frames: a green square, and a blue one laid into its middle."""
    part = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    flat = lambda n, c: zlib.compress((b"\0" + bytes(c) * n) * n)
    frame = lambda i, n, at: part(b"fcTL", struct.pack(">IIIIIHHBB", i, n, n, at, at, 1, 2, 0, 1))
    return (b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", 100, 100, 8, 6, 0, 0, 0)) + part(b"acTL", struct.pack(">II", 2, 0))
            + frame(0, 100, 0) + part(b"IDAT", flat(100, (0, 200, 0, 255))) + frame(1, 40, 30) + part(b"fdAT", struct.pack(">I", 2) + flat(40, (0, 0, 220, 255)))
            + part(b"IEND", b""))


# A red square that turns, as a vector sticker.
VECTOR = {"v": "5.5.2", "fr": 30, "ip": 0, "op": 60, "w": 320, "h": 320, "nm": "turn", "ddd": 0, "assets": [], "layers": [
    {"ddd": 0, "ind": 1, "ty": 4, "nm": "s", "sr": 1, "ip": 0, "op": 60, "st": 0, "bm": 0, "ao": 0,
     "ks": {"o": {"a": 0, "k": 100}, "r": {"a": 1, "k": [{"t": 0, "s": [0], "i": {"x": [1], "y": [1]}, "o": {"x": [0], "y": [0]}}, {"t": 60, "s": [90]}]},
            "p": {"a": 0, "k": [160, 160, 0]}, "a": {"a": 0, "k": [0, 0, 0]}, "s": {"a": 0, "k": [100, 100, 100]}},
     "shapes": [{"ty": "gr", "it": [{"ty": "rc", "d": 1, "s": {"a": 0, "k": [200, 200]}, "p": {"a": 0, "k": [0, 0]}, "r": {"a": 0, "k": 0}},
                                    {"ty": "fl", "c": {"a": 0, "k": [1, 0, 0, 1]}, "o": {"a": 0, "k": 100}, "r": 1},
                                    {"ty": "tr", "p": {"a": 0, "k": [0, 0]}, "a": {"a": 0, "k": [0, 0]}, "s": {"a": 0, "k": [100, 100]}, "r": {"a": 0, "k": 0}, "o": {"a": 0, "k": 100}}]}]}]}


def sticker(path):
    """One of Discord's, when FAKE_STICKERS names a folder that has it."""
    own = os.path.join(os.environ.get("FAKE_STICKERS") or "/nowhere", os.path.basename(path))
    if os.path.exists(own):
        return open(own, "rb").read()
    return json.dumps(VECTOR).encode() if path.endswith(".json") else moving_png()


def seal(der, data):
    """What Discord does: closes `data` with the key the program sent."""
    with tempfile.TemporaryDirectory() as d:
        open(f"{d}/k.der", "wb").write(der)
        open(f"{d}/in", "wb").write(data)
        subprocess.run(["openssl", "pkeyutl", "-encrypt", "-pubin", "-keyform", "DER", "-inkey", f"{d}/k.der", "-in", f"{d}/in", "-out", f"{d}/out",
                        "-pkeyopt", "rsa_padding_mode:oaep", "-pkeyopt", "rsa_oaep_md:sha256", "-pkeyopt", "rsa_mgf1_md:sha256"], check=True)
        return base64.b64encode(open(f"{d}/out", "rb").read()).decode()


phone_key = [b""]
scanned = threading.Event()
lose_script = threading.Event()
page_shown = threading.Event()
# Tokens taken; one Discord gave in place of another; whether the account's sign-in was ended.
taken = {TOKEN}
revoked = threading.Event()
logins = []
# With "keeper" the account owns the server. What it was asked to run or press, by nonce.
KEEPER = "keeper" in sys.argv
# With "bot" it treats who comes as a bot: another token, servers one by one, less allowed.
BOT = "bot" in sys.argv
# Private conversations that strangers ask for: one is accepted and the other declined.
ASKS = {"3101": (BEN, {"is_message_request": True, "is_message_request_timestamp": "2026-12-01T10:00:00+00:00", "is_spam": False}),
        "3102": ({"id": "1000077", "username": "prizes", "global_name": "Prizes", "discriminator": "0", "avatar": None}, {"is_message_request": True, "is_spam": True})} if "asks" in sys.argv else {}
# With "calls" there is a voice channel that all may use.
CALLS = "calls" in sys.argv
# With "voice-messages" all may send voice messages, without adding a voice channel.
VOICE_MESSAGES = "voice-messages" in sys.argv
if "lose-script" in sys.argv:
    lose_script.set()


class Socket:
    def __init__(self, h):
        self.h, self.seq, self.open = h, 0, True
        self.out, self.packing = threading.Lock(), threading.Lock()
        self.press = None

    def frame(self, op, data):
        with self.out:
            n = len(data)
            head = bytes([0x80 | op]) + (bytes([n]) if n < 126 else b"\x7e" + struct.pack(">H", n) if n < 65536 else b"\x7f" + struct.pack(">Q", n))
            self.h.wfile.write(head + data)
            self.h.wfile.flush()

    def send(self, o):
        data = json.dumps(o).encode()
        if not self.press:
            return self.frame(1, data)
        with self.packing:
            self.frame(2, self.press.compress(data) + self.press.flush(zlib.Z_SYNC_FLUSH))

    def event(self, kind, d):
        self.seq += 1
        self.send({"op": 0, "t": kind, "s": self.seq, "d": d})

    def close(self, code):
        self.open = False
        try:
            self.frame(8, struct.pack(">H", code))
        except OSError:
            pass

    def read(self):
        """The next message as text, or None once closed."""
        whole = b""
        while True:
            head = self.h.rfile.read(2)
            if len(head) < 2:
                return None
            n = head[1] & 127
            if n == 126:
                n = struct.unpack(">H", self.h.rfile.read(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self.h.rfile.read(8))[0]
            assert head[1] & 128, "a client must mask its frames"
            key = self.h.rfile.read(4)
            data = bytes(c ^ key[i % 4] for i, c in enumerate(self.h.rfile.read(n)))
            op = head[0] & 15
            if op == 8:
                return None
            if op == 9:
                self.frame(10, data)
                continue
            whole += data
            if head[0] & 128:
                return whole.decode()


players = []          # the user's connections that play along


def tell_game():
    tell_all("EMBEDDED_ACTIVITY_UPDATE_V2", {"application_id": "910", "launch_id": "7700", "composite_instance_id": f"i-7700-gc-{GUILD}-{GENERAL}", "guild_id": GUILD,
                                             "location": {"id": f"gc-{GUILD}-{GENERAL}", "kind": "gc", "channel_id": GENERAL, "guild_id": GUILD},
                                             "participants": [{"user_id": ME["id"], "session_id": x, "nonce": None} for x in players]})


def tell_all(kind, d):
    with lock:
        for s in list(sockets):
            try:
                s.event(kind, d)
            except OSError:
                sockets.remove(s)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def answer(self, status, body=None, kind="application/json", **headers):
        data = body if isinstance(body, bytes) else b"" if body is None else json.dumps(body).encode()
        self.send_response(status)
        if self.path.startswith("/api/"):
            # As Discord marks a browser, so that it is known again.
            self.send_header("Set-Cookie", "__dcfduid=d1; Max-Age=31536000; Path=/; HttpOnly; SameSite=Lax")
        if status != 204:
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.end_headers()
        if status != 204:
            self.wfile.write(data)

    def upgrade(self):
        accept = base64.b64encode(hashlib.sha1((self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.close_connection = True
        return Socket(self)

    def gateway(self):
        log(call=self.headers.get_all("User-Agent"), origin=self.headers.get("Origin"), query=self.path.partition("?")[2])
        s = self.upgrade()
        if "compress=zlib-stream" in self.path:
            s.press = zlib.compressobj()
        s.send({"op": 10, "d": {"heartbeat_interval": 1000}})
        while s.open:
            text = s.read()
            if text is None:
                break
            m = json.loads(text)
            log(gateway=m["op"], d=m.get("d"))
            if m["op"] == 1:
                s.send({"op": 11})
            elif m["op"] == 2:
                if revoked.is_set() or m["d"]["token"] not in taken:
                    s.close(4004)
                    break
                if BOT and m["d"].get("intents", 0) & (2 | 256):
                    s.close(4014)
                    break
                r = ready()
                caps = m["d"].get("capabilities", 0)
                if caps & 256 and NEW_TOKEN not in taken:
                    # Discord may hand out a new token on the way in; both work from then on.
                    taken.add(NEW_TOKEN)
                    r["auth_token"] = NEW_TOKEN
                later = None
                if caps & 16:
                    r, later = dehydrated(r, caps & 32)
                if BOT:
                    r = {k: r[k] for k in ("v", "session_id", "resume_gateway_url")} | {"user": ME | {"bot": True}, "guilds": [{"id": g["id"], "unavailable": True} for g in r["guilds"]], "private_channels": []}
                s.event("READY", r)
                if BOT:
                    for g in ready()["guilds"]:
                        s.event("GUILD_CREATE", g)
                if later:
                    s.event("READY_SUPPLEMENTAL", later)
                with lock:
                    sockets.append(s)
            elif m["op"] == 6:
                if revoked.is_set() or m["d"]["token"] not in taken:
                    s.close(4004)
                    break
                s.seq = m["d"]["seq"]
                s.event("RESUMED", {})
                with lock:
                    sockets.append(s)
            elif m["op"] == 8 and "user_ids" in m["d"]:
                s.event("GUILD_MEMBERS_CHUNK", {"guild_id": m["d"]["guild_id"], "chunk_index": 0, "chunk_count": 1, "not_found": [],
                                                "members": [{"user": u, "nick": "Benny" if u is BEN else None, "roles": ["2100"] if u is ANA else []} for u in (ME, ANA, BEN) if u["id"] in m["d"]["user_ids"]]})
            elif m["op"] == 14:
                g = m["d"]["guild_id"]
                s.event("GUILD_MEMBER_LIST_UPDATE", {"guild_id": g, "id": "everyone", "member_count": 3, "online_count": 2,
                        "groups": [{"id": "2100", "count": 1}, {"id": "online", "count": 2}],
                        "ops": [{"op": "SYNC", "range": [0, 99], "items": [{"group": {"id": "2100", "count": 1}}, {"member": {"user": ANA, "roles": ["2100"], "presence": {"user": {"id": ANA["id"]}, "status": "online", "activities": []}}},
                                 {"group": {"id": "online", "count": 2}}, {"member": {"user": ME, "roles": []}}, {"member": {"user": BEN, "roles": []}}]}]})
        with lock:
            if s in sockets:
                sockets.remove(s)

    def phone(self):
        s = self.upgrade()
        log(qr_origin=self.headers["Origin"])
        s.send({"op": "hello", "timeout_ms": 120000, "heartbeat_interval": 1000})
        nonce = os.urandom(32)
        while s.open:
            text = s.read()
            if text is None:
                return
            m = json.loads(text)
            log(qr=m["op"])
            if m["op"] == "heartbeat":
                s.send({"op": "heartbeat_ack"})
            elif m["op"] == "init":
                phone_key[0] = der = base64.b64decode(m["encoded_public_key"])
                s.send({"op": "nonce_proof", "encrypted_nonce": seal(der, nonce)})
            elif m["op"] == "nonce_proof":
                good = m["nonce"] == base64.urlsafe_b64encode(nonce).decode().rstrip("=")
                log(qr_proof=good)
                if not good:
                    s.close(4001)
                    return
                s.send({"op": "pending_remote_init", "fingerprint": base64.urlsafe_b64encode(hashlib.sha256(der).digest()).decode().rstrip("=")})

                def scan():
                    scanned.wait()
                    s.send({"op": "pending_ticket", "encrypted_user_payload": seal(der, f"{ME['id']}:0:0:me".encode())})
                    time.sleep(1.5)
                    s.send({"op": "pending_login", "ticket": "ticket-1"})
                threading.Thread(target=scan, daemon=True).start()

    def body(self):
        return self.rfile.read(int(self.headers.get("Content-Length") or 0))

    def do(self, verb):
        path, _, query = self.path.partition("?")
        if path.rstrip("/") == "/gateway":
            return self.gateway()
        if path.rstrip("/") == "/qr":
            return self.phone()
        if path == "/login":
            # Discord's page as far as it matters: once someone is in, it asks for things with their token.
            log(page=self.headers.get("User-Agent"))
            if page_shown.is_set():
                lose_script.clear()
            page_shown.set()
            return self.answer(200, b'<title>Sign in</title><script src="/page.js"></script>', "text/html")
        if path == "/robots.txt":
            return self.answer(200, b"User-agent: *", "text/plain")
        if path.startswith("/channels/"):
            # Discord's page as far as an activity goes: with a token where it keeps one it has a connection of its own, and
            # shows the game once that one plays along, as the first of the user's. Before that it has something to ask.
            # It says what can be seen of it at each step: the page itself never, the question, then the game alone.
            return self.answer(200, b"""<title>Channel</title><nav style="position:fixed;inset:0;background:#c33;z-index:5">All of Discord</nav>
                <div data-list-id="chat-messages"></div>
                <div id="small" style="position:absolute;left:300px;top:200px;width:200px;height:100px;overflow:hidden;transform:scale(.5)"></div><script>
                const nav = document.querySelector("nav");
                const seen = o => fetch("/looked", {method: "POST", body: JSON.stringify(Object.assign({page: getComputedStyle(nav).visibility, title: document.title}, o))});
                const at = (x, y) => document.elementFromPoint(x, y);
                const told = JSON.parse(localStorage.getItem("token"));
                fetch("/seated" + location.pathname, {method: "POST", body: JSON.stringify(told)});
                const look = setInterval(async () => {
                    if (!(await (await fetch("/playing")).json())) return;
                    clearInterval(look);
                    const f = document.createElement("iframe");
                    f.src = "about:blank#910.discordsays.com";
                    f.style = "width:100%;height:100%;pointer-events:none";
                    await seen({step: "before"});
                    const ask = document.createElement("div");
                    ask.innerHTML = '<div role="dialog" aria-modal="true" style="position:fixed;inset:100px;z-index:9;background:#fff"><button style="width:100%;height:100%">Allow</button></div>';
                    document.body.append(ask);
                    document.getElementById("small").append(f);
                    setTimeout(async () => {
                        await seen({step: "asked", front: at(innerWidth / 2, innerHeight / 2)?.tagName});
                        ask.remove();
                        setTimeout(() => {
                            const r = f.getBoundingClientRect();
                            seen({step: "game", front: at(5, 5)?.tagName, whole: r.x === 0 && r.y === 0 && r.width === innerWidth && r.height === innerHeight});
                        }, 600);
                    }, 600);
                }, 200)</script>""", "text/html")
        if path == "/playing":
            return self.answer(200, players[:1] == ["w1"])
        if path == "/page.js":
            log(script=True)
            if lose_script.is_set():
                # As when the browser drops what it is loading: the page stays white until it is loaded again. A browser that
                # asks once more for the script by itself, on a new connection, does not get it either.
                self.close_connection = True
                return self.connection.shutdown(socket.SHUT_RDWR)
            return self.answer(200, b"""
                const ask = (url, token) => fetch(url, {headers: {Authorization: token}});
                setTimeout(() => { ask("/elsewhere", "not-for-discord"); ask("/api/v9/x", "undefined") }, 300);
                const login = () => fetch("/api/v9/auth/login", {method: "POST", body: JSON.stringify({password: "a-secret-word"})});
                setTimeout(login, 700);
                setTimeout(login, 1200);
                setTimeout(login, 2600);
                // Discord's page says what it runs on with each request; this one has its own build number.
                const props = btoa(JSON.stringify({os: "Linux", browser: "Chrome", device: "", system_locale: "en-GB", has_client_mods: false,
                    browser_user_agent: navigator.userAgent, browser_version: "159.0.0.0", release_channel: "stable", client_build_number: 123456,
                    client_event_source: null, client_launch_id: "11111111-1111-4111-8111-111111111111", client_app_state: "unfocused"}));
                setTimeout(() => fetch("/api/v9/users/@me", {headers: {Authorization: "test-token", "X-Super-Properties": props,
                    "X-Discord-Locale": "en-GB", "X-Discord-Timezone": "Europe/Tirane"}}), 3000 * SLOW)""".replace(b"SLOW", os.environ.get("SLOW", "1").encode()), "text/javascript")
        if path == "/slow":
            return self.answer(200, {})
        raw = self.body()
        if path == "/looked":
            log(looked=json.loads(raw))
            return self.answer(200, {})
        if path.startswith("/seated/"):
            log(seated=[path.removeprefix("/seated"), json.loads(raw or b"null")])
            tell_all("SESSIONS_REPLACE", [{"session_id": x, "client_info": {"client": "web", "os": "linux", "version": 0}, "status": "online", "activities": []} for x in ("s1", "w1")])
            return self.answer(200, {})
        if path == "/api/v9/auth/login":
            logins.append(1)
            if len(logins) < 3:
                return self.answer(400, {"captcha_key": [("captcha-required", "invalid-response")[len(logins) - 1]], "captcha_service": "hcaptcha"})
            return self.answer(200, {"token": "test-token", "user_id": "1000001"})
        if path == "/control":
            o = json.loads(raw)
            if "say" in o:
                m = message(o.get("in", GENERAL), ANA, o["say"], **o.get("with", {}))
                if "to_old" in o:
                    # An answer to something the user wrote long before what a client asks for at first.
                    old = message(m["channel_id"], ME, o["to_old"], time.time() - 90000)
                    channels[m["channel_id"]].insert(0, old)
                    m.update(type=19, message_reference={"channel_id": m["channel_id"], "message_id": old["id"], "guild_id": GUILD}, referenced_message=old)
                channels[m["channel_id"]].append(m)
                tell_all("MESSAGE_CREATE", m)
            if "event" in o:
                tell_all(o["event"], o["d"])
            if o.get("do") == "slow":
                slow[o["in"]] = [o["for"], 0]
            if o.get("do") == "revoke":
                revoked.set()
            if o.get("do") == "scan":
                scanned.set()
            if o.get("do") == "typing":
                tell_all("TYPING_START", {"channel_id": GENERAL, "guild_id": GUILD, "user_id": BEN["id"], "timestamp": int(time.time())})
            if o.get("do") in ("drop", "reconnect"):
                with lock:
                    for s in list(sockets):
                        s.send({"op": 7, "d": None}) if o["do"] == "reconnect" else s.close(4000)
                    sockets.clear()
            return self.answer(200, {})
        if path == "/releases/latest":
            # GitHub, where bludcord looks for a newer one of itself.
            log(release=dict(self.headers.items()))
            return self.answer(200, {"tag_name": "v99.0.0"}) if "newer" in sys.argv else self.answer(404, {"message": "Not Found"})
        if path == "/blood/releases":
            # GitHub again, for the releases of Blood.
            log(versions=dict(self.headers.items()))
            return self.answer(200, [{"tag_name": f"v0.0.{n}", "published_at": f"2026-12-{n:02}T08:00:00Z"} for n in (24, 23, 22)])
        if path.startswith("/cdn/"):
            log(cdn=path, query=query, auth=self.headers.get("Authorization"))
            if path.endswith(".txt"):
                return self.answer(200, b"on paper " * 300_000, "text/plain")
            if path.endswith((".mp4", ".gif", ".webp")):
                return self.answer(200, film(path.rsplit("/", 1)[1]), {".mp4": "video/mp4", ".gif": "image/gif"}.get(path[-4:], "image/webp"))
            if path.startswith("/cdn/banners/") and os.environ.get("FAKE_BANNER"):
                return self.answer(200, open(os.environ["FAKE_BANNER"], "rb").read(), "image/png")
            if path.startswith("/cdn/stickers/"):
                return self.answer(200, sticker(path), "application/json" if path.endswith(".json") else "image/png")
            return self.answer(200, png(64, 64, path) if "attachments" not in path else png(320, 200, path), "image/png")
        kind = self.headers.get("Content-Type") or ""
        o = json.loads(raw) if kind.startswith("application/json") and raw else None
        log(rest=verb, path=path, query=query, body=o if o is not None else raw.decode("latin-1")[:3000], agents=self.headers.get_all("User-Agent"),
            auth=self.headers.get("Authorization"), props=props_of(self.headers.get("X-Super-Properties")), origin=self.headers.get("Origin"),
            heads=[k for k in self.headers.keys()], cookie=self.headers.get("Cookie"))
        p = path.removeprefix("/api/").split("/")[1:]
        if p == ["users", "@me", "remote-auth", "login"]:
            return self.answer(200, {"encrypted_token": seal(phone_key[0], TOKEN.encode())})
        if revoked.is_set() or self.headers.get("Authorization") not in ({"Bot " + TOKEN} if BOT else taken):
            return self.answer(401, {"message": "401: Unauthorized", "code": 0})
        if BOT and (p[-1] in ("ack", "settings", "profile") or p[-2:] == ["threads", "search"] or p[-1] == "search"):
            return self.answer(403, {"message": "Bots cannot use this endpoint", "code": 20001})
        self.route(verb, p, dict(x.partition("=")[::2] for x in query.split("&") if x), o, raw, kind)

    def interaction(self, o):
        """What a bot does with a command, a button, a list, and its own form."""
        n, d = o["nonce"], o["data"]
        done = lambda: tell_all("INTERACTION_SUCCESS", {"id": new_id(), "nonce": n})
        if o["type"] == 4:
            return tell_all("APPLICATION_COMMAND_AUTOCOMPLETE_RESPONSE", {"nonce": n, "choices": [{"name": "who has a drill", "value": "drill"}]})
        if o["type"] == 2 and d["type"] == 4:
            # An app begins its activity: the answer says only that it went well.
            done()
            players.append(o["session_id"])
            return tell_game()
        if o["type"] == 2 and d["name"] == "lend":
            done()
            m = message(o["channel_id"], BOT_USER, "", application_id="900", flags=32768, interaction_metadata={"id": "1", "type": 2, "name": "lend", "user": ME}, components=BUILT)
            channels[o["channel_id"]].append(m)
            return tell_all("MESSAGE_CREATE", m)
        if o["type"] == 3 and d["custom_id"] == "back":
            done()
            return tell_all("INTERACTION_MODAL_CREATE", {"id": "951", "channel_id": o["channel_id"], "nonce": n, "application": {"id": "900", "name": "Drip"}, "custom_id": "brought", "title": "What you bring back", "components": BROUGHT})
        if o["type"] == 2:
            m = message(o["channel_id"], BOT_USER, "Asking.", application_id="900", interaction={"id": "1", "type": 2, "name": d["name"], "user": ME}, components=[
                {"type": 1, "components": [{"type": 2, "style": 1, "label": "Say more", "custom_id": "more"}, {"type": 2, "style": 4, "label": "Fail", "custom_id": "fail"}]},
                {"type": 1, "components": [{"type": 3, "custom_id": "list", "placeholder": "Which one", "min_values": 1, "max_values": 2,
                                            "options": [{"label": "Hammer", "value": "h"}, {"label": "Saw", "value": "s"}, {"label": "Drill", "value": "d"}]}]}])
            channels[o["channel_id"]].append(m)
            done()
            return tell_all("MESSAGE_CREATE", m)
        if o["type"] == 3 and d["custom_id"] == "more":
            done()
            return tell_all("INTERACTION_MODAL_CREATE", {"id": "950", "channel_id": o["channel_id"], "nonce": n, "application": {"id": "900", "name": "Drip"}, "custom_id": "form", "title": "Tell more", "components": [
                {"type": 1, "components": [{"type": 4, "custom_id": "t", "label": "In short", "style": 1, "required": True, "max_length": 40}]}]})
        if o["type"] == 3 and d["custom_id"] == "fail":
            return tell_all("INTERACTION_FAILURE", {"id": new_id(), "nonce": n, "reason_code": 2})
        done()
        tell_all("MESSAGE_CREATE", message(o["channel_id"], BOT_USER, "Noted for you.", application_id="900", flags=64))

    def rule(self, verb, p, o, raw):
        """Running a server. None for what is not about that."""
        why = {"why": unquote(self.headers.get("X-Audit-Log-Reason") or "")}
        log(ruled=verb, path="/".join(p), **why)
        if p == ["guilds"] and verb == "POST":
            g = {"id": "4000", "name": o["name"], "icon": None, "owner_id": ME["id"], "member_count": 1, "roles": [{"id": "4000", "name": "@everyone", "permissions": "1024", "position": 0, "color": 0}],
                 "channels": [{"id": "4001", "type": 0, "name": "first", "position": 0, "permission_overwrites": []}], "members": [{"user": ME, "roles": []}], "emojis": [], "presences": [], "voice_states": [], "threads": []}
            tell_all("GUILD_CREATE", g)
            return self.answer(201, {k: g[k] for k in ("id", "name", "icon", "owner_id")})
        if p[0] == "invites":
            g = {"id": "2000", "name": "Test Hall", "icon": None}
            return self.answer(200, {"code": p[1], "guild": g, "guild_id": "2000", "channel": {"id": GENERAL, "name": "general", "type": 0}, "approximate_member_count": 3, "approximate_presence_count": 2, "inviter": ANA})
        if p[0] == "channels" and p[2:] == ["invites"]:
            return self.answer(200, {"code": "m4d3up", "channel": {"id": p[1]}, "guild": {"id": GUILD}})
        if p[2:] == ["channels"] and verb == "POST":
            c = {"id": "2050", "guild_id": GUILD, "position": 9, "permission_overwrites": [], **o}
            channels["2050"] = []
            tell_all("CHANNEL_CREATE", c)
            return self.answer(201, c)
        if p[2:3] == ["roles"] and o is not None:
            r = {"id": p[3] if len(p) > 3 else "2200", "position": 1, **o}
            tell_all("GUILD_ROLE_" + ("UPDATE" if len(p) > 3 else "CREATE"), {"guild_id": GUILD, "role": r})
            return self.answer(200, r)
        if p[2:] == ["bans"] and verb == "GET":
            return self.answer(200, [{"user": BEN, "reason": "loud"}])
        if p[2:] == ["audit-logs"]:
            return self.answer(200, {"users": [ME, BEN], "audit_log_entries": [{"id": new_id(), "user_id": ME["id"], "target_id": BEN["id"], "action_type": 22, "reason": "loud"}]})
        if p[2:3] == ["scheduled-events"]:
            return self.answer(200, [] if verb == "GET" else {"id": "77", **(o or {})})
        return self.answer(204)

    def route(self, verb, p, q, o, raw, kind):
        if p[-1] == "application-command-index":
            return self.answer(200, OWN_COMMANDS if p[0] == "users" else COMMANDS)
        if p == ["activities", GENERAL, "910"]:
            players.append(o["session_id"])
            tell_game()
            return self.answer(204)
        if p[-1] == "leave" and p[0] == "applications":
            players.remove(o["session_id"])
            tell_game()
            return self.answer(204)
        if p == ["interactions"]:
            if o is None:
                o = json.loads(raw.split(b'name="payload_json"')[1].split(b"\r\n\r\n", 1)[1].split(b"\r\n--")[0])
                log(handed=raw.count(b'name="files['), interaction=o)
            self.answer(204)
            return self.interaction(o)
        if p[0] == "gifs":
            return self.answer(200, ([{"id": "1", "title": "a cat", "url": "https://tenor.com/view/a-cat-1", "gif_src": f"{BASE}/cdn/cat.webp", "width": 200, "height": 150}] if "q" in q
                                     else {"categories": [{"name": "cats", "src": f"{BASE}/cdn/cats.png"}], "gifs": []}))
        if p == ["sticker-packs"]:
            return self.answer(200, {"sticker_packs": [{"id": "1", "name": "Wumpus", "stickers": [{"id": "801", "name": "Wave", "format_type": 1}]}]})
        if p[0] in ("guilds", "invites") and p[-1] != "search" and "threads" not in p or p[2:] == ["invites"]:
            return self.rule(verb, p, o, raw)
        if p[0] == "channels" and p[2:3] == ["messages"]:
            all_ = channels.setdefault(p[1], [])
            if len(p) == 3 and verb == "GET":
                got = all_
                if "before" in q:
                    got = [m for m in all_ if int(m["id"]) < int(q["before"])]
                if "after" in q:
                    got = [m for m in all_ if int(m["id"]) > int(q["after"])][:int(q["limit"])]
                if "around" in q:
                    i = next((i for i, m in enumerate(all_) if m["id"] == q["around"]), 0)
                    got = all_[max(i - 25, 0):i + 25]
                # Only the gateway says which server a message is in.
                return self.answer(200, [{k: v for k, v in m.items() if k != "guild_id"} for m in got[-int(q.get("limit", 50)):][::-1]])
            if len(p) == 3 and verb == "POST":
                if o is None:
                    o = json.loads(raw.split(b'name="payload_json"')[1].split(b"\r\n\r\n", 1)[1].split(b"\r\n--")[0])
                o.setdefault("content", "")
                if p[1] in slow:
                    every, free = slow[p[1]]
                    left = free - time.monotonic()
                    if left > 0:
                        return self.answer(429, {"message": "This action cannot be performed due to slowmode rate limit", "code": 20016, "global": False, "retry_after": round(left, 3)}, Retry_After=str(int(left) + 1))
                    slow[p[1]][1] = time.monotonic() + every
                if o["content"] == "wait for it":
                    now = time.monotonic()
                    until = retry_at.setdefault(p[1], now + 1)
                    if now < until:
                        return self.answer(429, {"message": "slow down", "retry_after": until - now, "global": False})
                if o["content"] == "no":
                    return self.answer(403, {"message": "Missing Permissions", "code": 50013})
                names = [x.split(b'"')[0].decode() for x in raw.split(b'filename="')[1:]] if raw else []
                m = message(p[1], ME, o["content"], nonce=o.get("nonce"), attachments=[
                    {"id": new_id(), "filename": n, "size": 70, "url": f"{BASE}/cdn/attachments/{p[1]}/9/{i}.png", "proxy_url": f"{BASE}/cdn/attachments/{p[1]}/9/{i}.png",
                     "width": 320, "height": 200, "content_type": "image/png"} for i, n in enumerate(names)])
                if o["content"].endswith("https://tenor.com/view/a-cat-1"):
                    m["embeds"] = [{"type": "gifv", "url": "https://tenor.com/view/a-cat-1", "provider": {"name": "Tenor"},
                                    "thumbnail": {"url": f"{BASE}/cdn/attachments/cat.png", "proxy_url": f"{BASE}/cdn/attachments/cat.png", "width": 320, "height": 200}}]
                if o.get("sticker_ids"):
                    m["sticker_items"] = [{"id": i, "name": "Wave", "format_type": 1} for i in o["sticker_ids"]]
                if o.get("poll"):
                    m["poll"] = {**{k: o["poll"][k] for k in ("question", "allow_multiselect", "layout_type")}, "answers": [{"answer_id": i + 1, **a} for i, a in enumerate(o["poll"]["answers"])],
                                 "expiry": "2030-01-01T00:00:00+00:00", "results": {"is_finalized": False, "answer_counts": []}}
                if o.get("message_reference", {}).get("type") == 1:
                    from_ = channels[o["message_reference"]["channel_id"]]
                    was = next(x for x in from_ if x["id"] == o["message_reference"]["message_id"])
                    m["message_snapshots"] = [{"message": {k: was[k] for k in ("content", "embeds", "attachments", "timestamp", "type")}}]
                elif o.get("message_reference"):
                    m["type"], m["message_reference"] = 19, o["message_reference"]
                    m["referenced_message"] = next((x for x in all_ if x["id"] == o["message_reference"]["message_id"]), None)
                all_.append(m)
                tell_all("MESSAGE_CREATE", m)
                return self.answer(200, m)
            if p[-1] == "ack":
                return self.answer(200, {"token": None})
            at = next((m for m in all_ if m["id"] == p[3]), None)
            if len(p) == 4 and verb == "PATCH":
                at.update(content=o["content"], edited_timestamp="2026-01-01T00:00:00+00:00")
                tell_all("MESSAGE_UPDATE", at)
                return self.answer(200, at)
            if len(p) == 4 and verb == "DELETE":
                all_.remove(at)
                tell_all("MESSAGE_DELETE", {"id": p[3], "channel_id": p[1], "guild_id": GUILD})
                return self.answer(204)
            if p[4:5] == ["reactions"] and verb == "GET":
                return self.answer(200, [ANA, BEN])
            if p[4:5] == ["reactions"]:
                tell_all("MESSAGE_REACTION_" + ("ADD" if verb == "PUT" else "REMOVE"),
                         {"user_id": ME["id"], "channel_id": p[1], "message_id": p[3], "guild_id": GUILD, "emoji": {"id": None, "name": unquote(p[5])}})
                return self.answer(204)
        if p[-1] == "pins":
            return self.answer(200, channels[p[1]][:1])
        if "threads" in p and verb == "POST":
            t = {"id": new_id(), "type": 11, "name": (o or {}).get("name", "?"), "parent_id": p[1], "guild_id": GUILD, "owner_id": ME["id"], "message_count": 0, "thread_metadata": {"archived": False}}
            channels[t["id"]] = [message(t["id"], ME, o["message"]["content"])]
            t["last_message_id"] = channels[t["id"]][0]["id"]
            tell_all("THREAD_CREATE", {**t, "newly_created": True})
            return self.answer(201, t)
        if "threads" in p:
            t = {"id": "2500", "type": 11, "name": "How does it work?", "parent_id": FORUM, "guild_id": GUILD, "owner_id": BEN["id"], "message_count": 4,
                 "last_message_id": new_id(), "thread_metadata": {"archived": False}}
            return self.answer(200, {"threads": [t], "members": [], "has_more": False, "total_results": 1, "first_messages": channels.setdefault("2500", [message("2500", BEN, "I mean it")])})
        if p[-1] == "search" and "sorted" not in limited:
            limited.add("sorted")
            return self.answer(202, {"message": "Index not yet available. Try again later", "code": 110000, "documents_indexed": 0, "retry_after": 1})
        if p[-1] == "search":
            hits = [m for m in channels[GENERAL] if unquote(q.get("content", "")) in m["content"]]
            return self.answer(200, {"total_results": len(hits), "messages": [[m] for m in hits[:25]]})
        if p[0] == "channels" and p[1] in ASKS and p[2:] == ["recipients", "@me"]:
            c = {"id": p[1], "type": 1, "recipients": [ASKS[p[1]][0]], "last_message_id": channels[p[1]][-1]["id"], "is_message_request": False, "is_spam": False}
            tell_all("CHANNEL_UPDATE" if verb == "PUT" else "CHANNEL_DELETE", c)
            return self.answer(200, c)
        if p[-1] == "typing":
            return self.answer(204)
        if p[-1] == "profile":
            return self.answer(200, {"user": {**ANA, "bio": "Grows things."}, "user_profile": {"bio": "Grows things."}})
        if p == ["users", "@me", "channels"]:
            return self.answer(200, {"id": DM, "type": 1, "recipients": [ANA], "last_message_id": channels[DM][-1]["id"]})
        return self.answer(204)

    def do_GET(self): self.do("GET")
    def do_POST(self): self.do("POST")
    def do_PUT(self): self.do("PUT")
    def do_PATCH(self): self.do("PATCH")
    def do_DELETE(self): self.do("DELETE")


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def handle_error(self, request, address):
        # A client that goes away in the middle is no fault of the server's.
        if not isinstance(sys.exc_info()[1], (ConnectionError, OSError)):
            super().handle_error(request, address)


if __name__ == "__main__":
    port = int(sys.argv[1])
    log_file = open(sys.argv[2], "w")
    BASE, WS = f"http://127.0.0.1:{port}", f"ws://127.0.0.1:{port}"
    fill()
    Server(("127.0.0.1", port), Handler).serve_forever()
