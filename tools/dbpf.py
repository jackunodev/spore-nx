"""Read and write the game's .package files (DBPF 2.0)."""
import struct
def fnv(s):
    h = 0x811c9dc5
    for c in s.lower().encode(): h = (h * 0x1000193 & 0xffffffff) ^ c
    return h
def unpack(d):
    """RefPack."""
    i = 2 + (4 if d[0] & 0x80 else 3) * (1 + (d[0] & 1)); o = bytearray()
    while i < len(d):
        c = d[i]; n = off = 0
        if c < 0x80: p, n, off, i = c & 3, (c >> 2 & 7) + 3, ((c & 0x60) << 3) + d[i + 1] + 1, i + 2
        elif c < 0xc0: p, n, off, i = d[i + 1] >> 6, (c & 63) + 4, ((d[i + 1] & 63) << 8) + d[i + 2] + 1, i + 3
        elif c < 0xe0: p, n, off, i = c & 3, ((c & 12) << 6) + d[i + 3] + 5, ((c & 16) << 12) + (d[i + 1] << 8) + d[i + 2] + 1, i + 4
        elif c < 0xfc: p, i = ((c & 31) << 2) + 4, i + 1
        else: o += d[i + 1:i + 1 + (c & 3)]; break
        o += d[i:i + p]; i += p
        for _ in range(n): o.append(o[-off])
    return bytes(o)
def index(path):
    """Yields (type, group, instance, read) for every resource."""
    f = open(path, 'rb'); h = f.read(96); n, size, at = (struct.unpack_from('<I', h, k)[0] for k in (36, 44, 64))
    f.seek(at); x = f.read(size)
    if not n: return
    flags, p, same = x[0], 4, [None] * 3
    for k in range(3):
        if flags >> k & 1: same[k], p = struct.unpack_from('<I', x, p)[0], p + 4
    for _ in range(n):
        key = []
        for k in range(2):
            if same[k] is None: key.append(struct.unpack_from('<I', x, p)[0]); p += 4
            else: key.append(same[k])
        if same[2] is None: p += 4
        inst, at, packed, _, how = struct.unpack_from('<4IH', x, p); p += 20
        def read(at=at, packed=packed, how=how):
            f.seek(at); d = f.read(packed & 0x7fffffff); return unpack(d) if how == 0xffff else d
        yield key[0], key[1], inst, read
def write(path, items):
    """items: [(type, group, instance, data)], stored as they are."""
    body, x = bytearray(96), bytearray(struct.pack('<II', 4, 0))
    for t, g, i, d in items:
        x += struct.pack('<6IHH', t, g, i, len(body), len(d) | 0x80000000, len(d), 0, 1); body += d
    struct.pack_into('<4sII', body, 0, b'DBPF', 2, 0)
    for k, v in ((36, len(items)), (44, len(x)), (60, 3), (64, len(body))): struct.pack_into('<I', body, k, v)
    open(path, 'wb').write(bytes(body) + bytes(x))
