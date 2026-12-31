"""A little web server with files made by ffmpeg, and all the ways a server can misbehave."""
import http.server, os, subprocess, threading, time

WINDOWS = os.name == "nt"
SECRET = os.path.join(os.environ.get("WINDIR", "C:/Windows"), "win.ini") if WINDOWS else "/etc/passwd"
SECRET_URL = ("file:///" + SECRET.replace("\\", "/")) if WINDOWS else "file:///etc/passwd"

def make(folder):
    def ff(name, *args):
        subprocess.run(["ffmpeg", "-v", "error", "-y", *args, os.path.join(folder, name)], check=True)
    sine = lambda hz, s: ["-f", "lavfi", "-i", f"sine=frequency={hz}:sample_rate=48000:duration={s}"]
    film = lambda s, size="640x360": ["-f", "lavfi", "-i", f"color=c=red:s={size}:r=30:d={s},drawbox=x=iw/2:w=iw/2:h=ih:color=blue:t=fill"]
    jobs = [
        ("film.mp4", *film(4), *sine(440, 4), "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest"),
        ("film.webm", *film(2, "320x180"), *sine(660, 2), "-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-c:a", "libopus", "-shortest"),
        ("mute.mp4", *film(1, "320x240"), "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p"),
        ("tone.ogg", *sine(880, 2), "-c:a", "libopus"),
        ("tone.mp3", *sine(520, 2), "-c:a", "libmp3lame"),
        ("tone.wav", *sine(700, 1)),
    ]
    ts = [threading.Thread(target=ff, args=j) for j in jobs]
    [t.start() for t in ts]
    [t.join() for t in ts]
    ff("turned.mp4", "-display_rotation", "-90", "-i", os.path.join(folder, "mute.mp4"), "-c", "copy")
    data = bytearray(open(os.path.join(folder, "film.mp4"), "rb").read())
    for i in range(3000, len(data) - 3000, 97):
        data[i] ^= 0x5A
    open(os.path.join(folder, "bent.mp4"), "wb").write(data)
    open(os.path.join(folder, "cut.webm"), "wb").write(open(os.path.join(folder, "film.webm"), "rb").read()[:9000])
    open(os.path.join(folder, "noise.mp4"), "wb").write(os.urandom(200000))
    open(os.path.join(folder, "list.m3u8"), "w").write("#EXTM3U\n#EXTINF:4,\n" + SECRET_URL + "\n#EXT-X-ENDLIST\n")
    open(os.path.join(folder, "concat.txt"), "w").write("ffconcat version 1.0\nfile " + SECRET.replace("\\", "/") + "\n")

class Web:
    def __init__(self, folder):
        web = self
        self.asked = []
        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, *a): pass
            def do_GET(self):
                web.asked.append((self.path, self.headers.get("Range")))
                kind, _, name = self.path[1:].partition("/")
                if not name: kind, name = "", kind
                if kind == "moved":
                    self.send_response(302)
                    self.send_header("Location", "/" + name)
                    self.send_header("Content-Length", "0")
                    return self.end_headers()
                if kind == "tofile":
                    self.send_response(302)
                    self.send_header("Location", SECRET_URL)
                    self.send_header("Content-Length", "0")
                    return self.end_headers()
                try:
                    data = open(os.path.join(folder, os.path.basename(name)), "rb").read()
                except OSError:
                    return self.send_error(404)
                r, start = self.headers.get("Range"), 0
                if r and kind != "norange":
                    start = int(r.split("=")[1].split("-")[0])
                    if start >= len(data):
                        self.send_response(416)
                        self.send_header("Content-Length", "0")
                        return self.end_headers()
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
                else:
                    self.send_response(200)
                body = data[start:]
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                try:
                    if kind == "breaks" and len(body) > 20000:  # the line drops half way, each time
                        self.wfile.write(body[:len(body) // 2])
                        self.wfile.flush()
                        try: self.connection.shutdown(2)
                        except OSError: pass
                        self.close_connection = True
                    elif kind == "slow":
                        for i in range(0, len(body), 4000):
                            self.wfile.write(body[i:i + 4000])
                            time.sleep(0.02)
                    else: self.wfile.write(body)
                except OSError:
                    self.close_connection = True
        class Server(http.server.ThreadingHTTPServer):
            request_queue_size = 128            # a burst of players is more than the default 5
            daemon_threads = True
        self.s = Server(("127.0.0.1", 0), H)
        self.url = f"http://127.0.0.1:{self.s.server_address[1]}/"
        threading.Thread(target=self.s.serve_forever, daemon=True).start()
