"""Encryption for the fake server: AES-GCM and ECDSA from libcrypto, XChaCha20-Poly1305 from libsodium
or, where there is no libsodium (Windows), written out here."""
import ctypes, ctypes.util, functools, glob, hmac, os, struct, sys, threading

def _crypto_library():
    if sys.platform == "darwin":
        import subprocess
        root = subprocess.check_output(["brew", "--prefix", "openssl"], text=True).strip()
        return ctypes.CDLL(os.path.join(root, "lib", "libcrypto.dylib"))
    name = ctypes.util.find_library("crypto")
    if name:
        try:
            return ctypes.CDLL(name)
        except OSError:
            pass
    # The OpenSSL that Python itself carries, in its DLLs folder.
    if os.name == "nt":
        for folder in (os.path.join(sys.base_prefix, "DLLs"), os.path.join(os.path.dirname(sys.executable), "DLLs")):
            for found in sorted(glob.glob(os.path.join(folder, "libcrypto-3*.dll"))):
                try:
                    return ctypes.CDLL(found)
                except OSError:
                    pass
    raise OSError("no libcrypto found")

def _sodium_library():
    if os.name == "nt":
        return None                       # nothing installs it here; the pure Python below is enough
    name = ctypes.util.find_library("sodium")
    return ctypes.CDLL(name) if name else None

_c = _crypto_library()
_s = _sodium_library()
if _s is not None:
    _s.sodium_init()
P, I, S = ctypes.c_void_p, ctypes.c_int, ctypes.c_size_t
for name, res, args in [
    ("EVP_CIPHER_CTX_new", P, []), ("EVP_aes_256_gcm", P, []),
    ("EVP_EncryptInit_ex", I, [P, P, P, P, P]), ("EVP_DecryptInit_ex", I, [P, P, P, P, P]),
    ("EVP_EncryptUpdate", I, [P, P, P, P, I]), ("EVP_DecryptUpdate", I, [P, P, P, P, I]),
    ("EVP_EncryptFinal_ex", I, [P, P, P]), ("EVP_DecryptFinal_ex", I, [P, P, P]),
    ("EVP_CIPHER_CTX_ctrl", I, [P, I, I, P]),
    # Apple Silicon passes variadic arguments differently from the fixed prefix.
    ("EVP_PKEY_Q_keygen", P, [P, ctypes.c_char_p, ctypes.c_char_p]),
    ("EVP_PKEY_get_octet_string_param", I, [P, ctypes.c_char_p, P, S, P]),
    ("EVP_MD_CTX_new", P, []), ("EVP_sha256", P, []), ("EVP_MD_CTX_free", None, [P]),
    ("EVP_DigestSignInit", I, [P, P, P, P, P]), ("EVP_DigestSign", I, [P, P, P, P, S]),
]:
    f = getattr(_c, name)
    f.restype = res
    if args is not None:
        f.argtypes = args
_ctx = _c.EVP_CIPHER_CTX_new()
_lock = threading.Lock()
_aes = _c.EVP_aes_256_gcm()

def alone(f):
    """Several servers run at once, each with threads, and all share the one context."""
    @functools.wraps(f)
    def g(*args):
        with _lock:
            return f(*args)
    return g

# ---- XChaCha20-Poly1305 without libsodium

_M32 = 0xFFFFFFFF

def _quarter(x, a, b, c, d):
    x[a] = (x[a] + x[b]) & _M32; x[d] ^= x[a]; x[d] = ((x[d] << 16) | (x[d] >> 16)) & _M32
    x[c] = (x[c] + x[d]) & _M32; x[b] ^= x[c]; x[b] = ((x[b] << 12) | (x[b] >> 20)) & _M32
    x[a] = (x[a] + x[b]) & _M32; x[d] ^= x[a]; x[d] = ((x[d] << 8) | (x[d] >> 24)) & _M32
    x[c] = (x[c] + x[d]) & _M32; x[b] ^= x[c]; x[b] = ((x[b] << 7) | (x[b] >> 25)) & _M32

def _chacha_rounds(x):
    for _ in range(10):
        _quarter(x, 0, 4, 8, 12); _quarter(x, 1, 5, 9, 13); _quarter(x, 2, 6, 10, 14); _quarter(x, 3, 7, 11, 15)
        _quarter(x, 0, 5, 10, 15); _quarter(x, 1, 6, 11, 12); _quarter(x, 2, 7, 8, 13); _quarter(x, 3, 4, 9, 14)

_CONST = (0x61707865, 0x3320646E, 0x79622D32, 0x6B206574)

def _hchacha20(key, nonce):
    x = list(_CONST) + list(struct.unpack("<8I", key)) + list(struct.unpack("<4I", nonce))
    _chacha_rounds(x)
    return struct.pack("<8I", x[0], x[1], x[2], x[3], x[12], x[13], x[14], x[15])

def _chacha20_block(key, counter, nonce):
    x = list(_CONST) + list(struct.unpack("<8I", key)) + [counter & _M32] + list(struct.unpack("<3I", nonce))
    w = x[:]
    _chacha_rounds(w)
    return struct.pack("<16I", *((w[i] + x[i]) & _M32 for i in range(16)))

def _chacha20_xor(key, counter, nonce, data):
    out = bytearray()
    for at in range(0, len(data), 64):
        block = _chacha20_block(key, counter + at // 64, nonce)
        chunk = data[at:at + 64]
        n = len(chunk)
        out += (int.from_bytes(chunk, "little") ^ int.from_bytes(block[:n], "little")).to_bytes(n, "little")
    return bytes(out)

def _poly1305(key, data):
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(key[16:32], "little")
    prime = (1 << 130) - 5
    acc = 0
    for at in range(0, len(data), 16):
        chunk = data[at:at + 16]
        acc = ((acc + int.from_bytes(chunk + b"\1", "little")) * r) % prime
    return ((acc + s) & ((1 << 128) - 1)).to_bytes(16, "little")

def _xchacha_seal(key, nonce, clear, body):
    subkey = _hchacha20(key, nonce[:16])
    n12 = bytes(4) + nonce[16:24]
    otk = _chacha20_block(subkey, 0, n12)[:32]
    text = _chacha20_xor(subkey, 1, n12, body)
    pad = lambda b: b + bytes(-len(b) % 16)
    tag = _poly1305(otk, pad(clear) + pad(text) + struct.pack("<QQ", len(clear), len(text)))
    return text + tag

def _xchacha_open(key, nonce, clear, body):
    if len(body) < 16:
        return None
    subkey = _hchacha20(key, nonce[:16])
    n12 = bytes(4) + nonce[16:24]
    otk = _chacha20_block(subkey, 0, n12)[:32]
    text, tag = body[:-16], body[-16:]
    pad = lambda b: b + bytes(-len(b) % 16)
    want = _poly1305(otk, pad(clear) + pad(text) + struct.pack("<QQ", len(clear), len(text)))
    if not hmac.compare_digest(want, tag):
        return None
    return _chacha20_xor(subkey, 1, n12, text)

class Cipher:
    """The two rtpsize modes; the nonce is the packet's last four bytes."""
    def __init__(self, mode, key):
        self.aes, self.key, self.n = "aes256_gcm" in mode, key, 0

    @alone
    def seal(self, clear, body):
        self.n += 1
        tail = struct.pack(">I", self.n)
        if self.aes:
            out, n, tag = ctypes.create_string_buffer(len(body) + 16), I(), ctypes.create_string_buffer(16)
            _c.EVP_EncryptInit_ex(_ctx, _aes, None, self.key, tail + bytes(8))
            _c.EVP_EncryptUpdate(_ctx, None, ctypes.byref(n), clear, len(clear))
            _c.EVP_EncryptUpdate(_ctx, out, ctypes.byref(n), body, len(body))
            _c.EVP_EncryptFinal_ex(_ctx, tag, ctypes.byref(n))
            _c.EVP_CIPHER_CTX_ctrl(_ctx, 16, 16, tag)
            return clear + out.raw[:len(body)] + tag.raw + tail
        if _s is not None:
            out, n = ctypes.create_string_buffer(len(body) + 16), ctypes.c_ulonglong()
            _s.crypto_aead_xchacha20poly1305_ietf_encrypt(out, ctypes.byref(n), body, ctypes.c_ulonglong(len(body)), clear,
                                                           ctypes.c_ulonglong(len(clear)), None, tail + bytes(20), self.key)
            return clear + out.raw + tail
        return clear + _xchacha_seal(self.key, tail + bytes(20), clear, body) + tail

    @alone
    def open(self, p, clear):
        if len(p) < clear + 20:
            return None
        head, body, tail = p[:clear], p[clear:-4], p[-4:]
        if self.aes:
            text, tag = body[:-16], body[-16:]
            out, n = ctypes.create_string_buffer(len(text) + 16), I()
            _c.EVP_DecryptInit_ex(_ctx, _aes, None, self.key, tail + bytes(8))
            _c.EVP_DecryptUpdate(_ctx, None, ctypes.byref(n), head, len(head))
            _c.EVP_DecryptUpdate(_ctx, out, ctypes.byref(n), text, len(text))
            _c.EVP_CIPHER_CTX_ctrl(_ctx, 17, 16, tag)
            return out.raw[:len(text)] if _c.EVP_DecryptFinal_ex(_ctx, out, ctypes.byref(n)) == 1 else None
        if _s is not None:
            out, n = ctypes.create_string_buffer(len(body)), ctypes.c_ulonglong()
            r = _s.crypto_aead_xchacha20poly1305_ietf_decrypt(out, ctypes.byref(n), None, body, ctypes.c_ulonglong(len(body)), head,
                                                               ctypes.c_ulonglong(len(head)), tail + bytes(20), self.key)
            return out.raw[:len(body) - 16] if r == 0 else None
        return _xchacha_open(self.key, tail + bytes(20), head, body)

class SigningKey:
    """ECDSA on P-256 with SHA-256, as the MLS suite of the calls has it."""
    def __init__(self):
        self.k = _c.EVP_PKEY_Q_keygen(None, None, b"EC", b"P-256")
        b, n = ctypes.create_string_buffer(200), S()
        assert _c.EVP_PKEY_get_octet_string_param(self.k, b"pub", b, 200, ctypes.byref(n)) == 1
        self.public = b.raw[:n.value]
        assert len(self.public) == 65 and self.public[0] == 4

    def sign(self, data):
        c = _c.EVP_MD_CTX_new()
        out, n = ctypes.create_string_buffer(200), S(200)
        assert _c.EVP_DigestSignInit(c, None, _c.EVP_sha256(), None, self.k) == 1
        assert _c.EVP_DigestSign(c, out, ctypes.byref(n), data, len(data)) == 1
        _c.EVP_MD_CTX_free(c)
        return out.raw[:n.value]
