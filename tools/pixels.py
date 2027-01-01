import struct, zlib


def pixels(path):
    """A picture bludcord took: width, height, and what gives the colour of a place."""
    data = open(path, "rb").read()
    at, idat = 8, b""
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        part = data[at + 8:at + 8 + n]
        if kind == b"IHDR":
            w, h, _, colour = struct.unpack(">IIBB", part[:10])
        if kind == b"IDAT":
            idat += part
        at += 12 + n
    k = {2: 3, 6: 4}[colour]
    raw, rows, last = zlib.decompress(idat), [], bytes(w * k)
    for y in range(h):
        f, row = raw[y * (w * k + 1)], bytearray(raw[y * (w * k + 1) + 1:(y + 1) * (w * k + 1)])
        for i in range(w * k):
            a, b, c = row[i - k] if i >= k else 0, last[i], last[i - k] if i >= k else 0
            if f == 1: row[i] = (row[i] + a) & 255
            elif f == 2: row[i] = (row[i] + b) & 255
            elif f == 3: row[i] = (row[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                row[i] = (row[i] + min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]) & 255
        rows.append(bytes(row))
        last = rows[-1]
    return w, h, lambda x, y: tuple(rows[y][x * k:x * k + 3])
