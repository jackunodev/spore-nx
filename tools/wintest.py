"""Compare the runtime's functions with the real ones of this PC's Windows. usage: wintest.py boot.elf image.bin"""
import ctypes as C, sys
sys.stdout.reconfigure(encoding='utf-8')
import itertools, random, struct, unicorn.arm64_const as A
from bootcmp import Arm, SIZE, IMAGE_SIZE
from emu import G, STACK

real = C.CDLL('msvcrt.dll')
k32 = C.WinDLL('kernel32.dll', use_last_error=True)
a = Arm(sys.argv[1], sys.argv[2])
a.call('rt_init', G, SIZE, IMAGE_SIZE)
cpu = a.call('rt_prepare')
BUF = 0x3000000
addr, bad, count = {}, [], {}


def native(name):
    if name not in addr:
        a.uc.mem_write(STACK, name.encode() + b'\0')
        addr[name] = a.call('rt_native', STACK)
        assert addr[name], name
    return addr[name]


def port(name, args):
    """args: int, float (double), bytes (narrow string), str (wide string), ('buf', n). Returns eax, edx, st0, buffers."""
    at, words, bufs = BUF, b'', []
    for x in args:
        if isinstance(x, float):
            words += struct.pack('<d', x)
            continue
        if isinstance(x, int):
            words += struct.pack('<I', x & 0xffffffff)
            continue
        data = x + b'\0' if isinstance(x, bytes) else x.encode('utf-16le') + b'\0\0' if isinstance(x, str) else b'\xcc' * x[1]
        a.uc.mem_write(G + at, data)
        bufs.append((at, len(data)))
        words += struct.pack('<I', at)
        at += len(data) + 15 & ~15
    esp = 0x2f0000
    a.uc.mem_write(G + esp, bytes(4) + words)
    a.uc.mem_write(cpu + 16, struct.pack('<I', esp))
    a.uc.mem_write(cpu + 36, struct.pack('<I', 0))
    a.code = None
    a.call('rt_call', cpu, native(name))
    assert a.code is None, (name, args, a.log[-1:])
    s = bytes(a.uc.mem_read(cpu, 128))
    top = struct.unpack_from('<I', s, 36)[0] & 7
    return (*struct.unpack_from('<2I', s, 0)[:1], struct.unpack_from('<I', s, 8)[0], struct.unpack_from('<d', s, 64 + 8 * top)[0],
            [bytes(a.uc.mem_read(G + p, n)) for p, n in bufs], bufs)


def win(fn, args, res=C.c_int):
    out, keep = [], []
    for x in args:
        if isinstance(x, float):
            out.append(C.c_double(x))
        elif isinstance(x, int):
            out.append(C.c_int(C.c_int32(x & 0xffffffff).value))
        else:
            data = x + b'\0' if isinstance(x, bytes) else x.encode('utf-16le') + b'\0\0' if isinstance(x, str) else b'\xcc' * x[1]
            b = C.create_string_buffer(data, len(data))
            keep.append(b)
            out.append(C.c_void_p(C.addressof(b)))
    fn.restype = res
    return fn(*out), [b.raw for b in keep], [C.addressof(b) for b in keep]


def check(name, args, got, want):
    count[name] = count.get(name, 0) + 1
    if got != want:
        bad.append('%s%r: port %r, Windows %r' % (name, args, got, want))


def cut(b, wide):
    n = 0
    while n < len(b) and any(b[n:n + 1 + wide]):
        n += 1 + wide
    return b[:n]


R = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
ints = [0, 1, -1, 7, 42, 255, 65535, 123456, 2**31 - 1, -2**31] + [R.randrange(-2**31, 2**31) for _ in range(6)]
dbl = [0.0, 1.0, -1.0, 0.5, 1.5, 2.5, 0.1, 123.456, -99.995, 1e-5, 1e10, 1e17, 3.14159265, 0.000123456, 999999.5, 1e40] + [R.uniform(-1e4, 1e4) for _ in range(12)]
words = [b'', b'a', b'abc', b'ABC', b'abd', b'Hello World', b'  12', b'zz.package', b'a.b.c', b'%d', b'spore spore']
wide = [w.decode() for w in words]

# formatted output
for f in [b'%d', b'%5d|', b'%-5d|', b'%05d', b'%+d', b'%x', b'%X', b'%#x', b'%u', b'%08x', b'%.3d', b'%c', b'% d', b'%ld', b'%hd', b'%I32d', b'%o', b'%i%%']:
    for v in ints:
        if f == b'%c':
            v = 32 + abs(v) % 90
        r = port('sprintf', [('buf', 400), f, v]); w = win(real.sprintf, [('buf', 400), f, v])
        check('sprintf', (f, v), (r[0], cut(r[3][0], 0)), (w[0] & 0xffffffff, cut(w[1][0], 0)))
for f in [b'%f', b'%.2f', b'%8.3f|', b'%-10.1f|', b'%.0f', b'%+f', b'%010.2f', b'%g', b'%.10g', b'%e', b'%.3E', b'%G']:
    for v in dbl:
        r = port('sprintf', [('buf', 400), f, v]); w = win(real.sprintf, [('buf', 400), f, v])
        check('sprintf', (f, v), (r[0], cut(r[3][0], 0)), (w[0] & 0xffffffff, cut(w[1][0], 0)))
for f in [b'%s', b'%10s|', b'%-10s|', b'%.2s', b'[%s]%%']:
    for v in words:
        r = port('sprintf', [('buf', 400), f, v]); w = win(real.sprintf, [('buf', 400), f, v])
        check('sprintf', (f, v), (r[0], cut(r[3][0], 0)), (w[0] & 0xffffffff, cut(w[1][0], 0)))
for n in range(0, 9):
    r = port('_snprintf', [('buf', 40), n, b'%s', b'abcdef']); w = win(real._snprintf, [('buf', 40), n, b'%s', b'abcdef'])
    check('_snprintf', (n,), (r[0], r[3][0]), (w[0] & 0xffffffff, w[1][0]))

# numbers to digits
for v in dbl:
    for n in (0, 1, 2, 5, 10, 17):
        for f in ('_ecvt', '_fcvt'):
            args = [v, n, ('buf', 4), ('buf', 4)]
            r = port(f, args); w = win(getattr(real, f), args, C.c_char_p)
            check(f, (v, n), (cut(bytes(a.uc.mem_read(G + r[0], 100)), 0), r[3]), (w[0], w[1]))
for v in ints:
    for radix in (2, 8, 10, 16, 36):
        for f, z in (('_ltoa', 0), ('_ultoa', 0), ('_ltow', 1), ('_ultow', 1)):
            r = port(f, [v, ('buf', 80), radix]); w = win(getattr(real, f), [v, ('buf', 80), radix], C.c_void_p)
            check(f, (v, radix), cut(r[3][0], z), cut(w[1][0], z))

# text to numbers and scanning
nums = [b'0', b'12', b'-7', b'+9', b' 42x', b'0x1F', b'ff', b'077', b'4294967295', b'99999999999', b'-99999999999', b'', b'abc', b'3000000000']
for s in nums:
    for radix in (0, 10, 16, 8):
        for f, t in (('strtol', s), ('strtoul', s), ('wcstol', s.decode()), ('wcstoul', s.decode())):
            r = port(f, [t, ('buf', 4), radix]); w = win(getattr(real, f), [t, ('buf', 8), radix])
            check(f, (s, radix), (r[0], struct.unpack('<I', r[3][1])[0] - r[4][0][0]), (w[0] & 0xffffffff, struct.unpack('<Q', w[1][1])[0] - w[2][0]))
    check('atoi', s, port('atoi', [s])[0], win(real.atoi, [s])[0] & 0xffffffff)
for s in [b'1.5', b'-2.25e3', b'.5', b'7', b' 3.0f', b'x', b'1e400', b'0.1', b'123456789.123456789']:
    check('strtod', s, port('strtod', [s, 0])[2], win(real.strtod, [s, 0], C.c_double)[0])
    check('wcstod', s, port('wcstod', [s.decode(), 0])[2], win(real.wcstod, [s.decode(), 0], C.c_double)[0])
for s, f in [(b'12 34', b'%d %d'), (b'12,34', b'%d,%d'), (b'1.5 abc', b'%f %s'), (b'0x1f', b'%x'), (b'ff 10', b'%x %x'), (b'abc123', b'%[a-z]%d'), (b'12345', b'%2d%3d'),
             (b'', b'%d'), (b'x', b'%d'), (b'7 z', b'%d %c'), (b'key=value', b'%[^=]=%s'), (b'5 6', b'%*d %d'), (b'12-34', b'%d-%n'), (b'1 x', b'%d %d')]:
    for name, x, y in (('sscanf', s, f), ('swscanf', s.decode(), f.decode())):
        r = port(name, [x, y, ('buf', 64), ('buf', 64)]); w = win(getattr(real, name), [x, y, ('buf', 64), ('buf', 64)])
        check(name, (s, f), (r[0], r[3][2:]), (w[0] & 0xffffffff, w[1][2:]))

# strings
sign = lambda v: (C.c_int32(v & 0xffffffff).value > 0) - (C.c_int32(v & 0xffffffff).value < 0)
for x, y in itertools.product(words, words):
    for f in ('strcmp', '_stricmp'):
        check(f, (x, y), sign(port(f, [x, y])[0]), sign(win(getattr(real, f), [x, y])[0]))
    check('_wcsicmp', (x, y), sign(port('_wcsicmp', [x.decode(), y.decode()])[0]), sign(win(real._wcsicmp, [x.decode(), y.decode()])[0]))
    for f in ('strncmp', '_strnicmp'):
        check(f, (x, y), sign(port(f, [x, y, 2])[0]), sign(win(getattr(real, f), [x, y, 2])[0]))
    for f in ('strstr', 'strpbrk'):
        r = port(f, [x, y]); w = win(getattr(real, f), [x, y], C.c_void_p)
        check(f, (x, y), r[0] and r[0] - r[4][0][0], (w[0] or 0) and w[0] - w[2][0])
    r = port('wcsstr', [x.decode(), y.decode()]); w = win(real.wcsstr, [x.decode(), y.decode()], C.c_void_p)
    check('wcsstr', (x, y), r[0] and r[0] - r[4][0][0], (w[0] or 0) and w[0] - w[2][0])
    for f in ('strspn', 'strcspn'):
        check(f, (x, y), port(f, [x, y])[0], win(getattr(real, f), [x, y])[0])
    check('wcscspn', (x, y), port('wcscspn', [x.decode(), y.decode()])[0], win(real.wcscspn, [x.decode(), y.decode()])[0])
    r = port('CompareStringW', [0x409, 1, x.decode(), -1, y.decode(), -1]); w = win(k32.CompareStringW, [0x409, 1, x.decode(), -1, y.decode(), -1])
    if x.isalnum() and y.isalnum():
        check('CompareStringW', (x, y), r[0], w[0])
for ch in range(256):
    for f in ('isupper', 'isprint', 'isdigit', 'isspace', 'isalnum', 'isalpha', 'isxdigit'):
        check(f, ch, port(f, [ch])[0] != 0, win(getattr(real, f), [ch])[0] != 0)
    for f in ('tolower', 'toupper'):
        check(f, ch, port(f, [ch])[0], win(getattr(real, f), [ch])[0])
    if ch < 128:
        for m in (1, 2, 4, 8, 0x10, 0x20, 0x80, 0x103, 0x107):
            check('iswctype', (ch, m), port('iswctype', [ch, m])[0] != 0, win(real.iswctype, [ch, m])[0] != 0)

# paths; both sides use absolute names, so the current folder does not matter
for p in ['C:\\a\\b', 'C:\\a\\..\\b', 'C:/a//b/./c', 'C:\\', 'C:\\a\\', 'C:\\a\\..\\..\\b', 'C:\\Games\\SPORE\\Data\\x.package']:
    r = port('GetFullPathNameW', [p, 260, ('buf', 520), ('buf', 4)]); w = win(k32.GetFullPathNameW, [p, 260, ('buf', 520), ('buf', 8)])
    check('GetFullPathNameW', p, cut(r[3][1], 1).decode('utf-16le').rstrip('\\'), cut(w[1][1], 1).decode('utf-16le').rstrip('\\'))

# text conversion
texts = ['abc', 'é', 'naïve €', '日本', '😀x', '']
for t in texts:
    for size in (0, 2, 5, 100):
        for n in (-1, len(t.encode('utf-16le')) // 2):
            if n == 0:
                continue
            args = [65001, 0, t, n, ('buf', 100) if size else 0, size, 0, 0]
            r = port('WideCharToMultiByte', args); w = win(k32.WideCharToMultiByte, args)
            check('WideCharToMultiByte', (t, size, n), (r[0], r[3][1][:r[0]] if size else 0), (w[0], w[1][1][:w[0]] if size else 0))
            u = t.encode()
            args = [65001, 0, u, -1 if n < 0 else len(u), ('buf', 200) if size else 0, size]
            r = port('MultiByteToWideChar', args); w = win(k32.MultiByteToWideChar, args)
            check('MultiByteToWideChar', (t, size, n), (r[0], r[3][1][:2 * r[0]] if size else 0), (w[0], w[1][1][:2 * w[0]] if size else 0))

# calendar
for _ in range(200):
    t = R.randrange(0, 4 * 10**9)
    b = struct.pack('<q', t)
    a.uc.mem_write(G + BUF + 0x10000, b)
    r = port('_localtime64', [BUF + 0x10000]); q = C.c_int64(t); real._gmtime64.restype = C.POINTER(C.c_int * 9)
    check('_localtime64', t, struct.unpack('<9i', a.uc.mem_read(G + r[0], 36)), tuple(real._gmtime64(C.byref(q)).contents))
    r = port('_mktime64', [r[0]])
    check('_mktime64', t, r[0] | r[1] << 32, t)
    y, m, d, h, mi, s, ms = R.randrange(1970, 2100), R.randrange(1, 13), R.randrange(1, 29), R.randrange(24), R.randrange(60), R.randrange(60), R.randrange(1000)
    st = struct.pack('<8H', y, m, 0, d, h, mi, s, ms)
    a.uc.mem_write(G + BUF + 0x10000, st)
    r = port('SystemTimeToFileTime', [BUF + 0x10000, ('buf', 8)]); f = C.c_uint64(); k32.SystemTimeToFileTime(st, C.byref(f))
    check('SystemTimeToFileTime', (y, m, d), struct.unpack('<Q', r[3][0])[0], f.value)

print('%d comparisons of %d functions, %d differ' % (sum(count.values()), len(count), len(bad)))
for x in bad[:int(sys.argv[4]) if len(sys.argv) > 4 else 40]:
    print('  ' + x.replace(r'\xcc', '')[:300])
sys.exit(bool(bad))
