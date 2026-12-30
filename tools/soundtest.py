"""Check the sound layer without the game: create buffers through the guest's DirectSound objects, let a fake clock run, and
measure the mixed output. usage: soundtest.py boot.elf image.bin [out.wav]   (about 20 s; nothing is played)"""
import struct, sys
import numpy as np
import unicorn as U, unicorn.arm64_const as A
from bootcmp import Arm, SIZE, IMAGE_SIZE
from emu import G
RATE = 48000
PCM_GUID = struct.pack('<4I', 1, 0x100000, 0xaa000080, 0x719b3800)
FLOAT_GUID = struct.pack('<4I', 3, 0x100000, 0xaa000080, 0x719b3800)
VOLUME, PAN, FREQ = 0x80, 0x40, 0x20


class Machine(Arm):
    """The runtime with a clock the test moves; the recording of the mix is kept in memory."""
    def __init__(self, elf, image):
        self.wav = bytearray()
        super().__init__(elf, image)
        self.call('rt_init', G, SIZE, IMAGE_SIZE)
        self.c = self.call('rt_prepare')
        self.uc.mem_write(G + 0x150000, b'\xcc' * 0x1000)      # scratch for arguments, on the main thread's unused stack
        self.scratch = 0x150000

    def svc(self, uc, n, x):
        k = uc.reg_read(A.UC_ARM64_REG_X8)
        a, b, c, d = (uc.reg_read(A.UC_ARM64_REG_X0 + i) for i in range(4))
        r = None
        if n == 2 and k == 3:
            r = self.t
        elif n == 2 and k == 20:
            r = 1                                               # user/sound.wav
        elif n == 2 and k == 26:
            r = 0
        elif n == 2 and k == 23:
            self.wav[d:d + c] = uc.mem_read(b, c)
            r = c
        if r is None:
            return super().svc(uc, n, x)
        uc.reg_write(A.UC_ARM64_REG_X0, r)

    def rd(self, a, n=1):
        v = struct.unpack('<%dI' % n, self.uc.mem_read(G + a, 4 * n))
        return v if n > 1 else v[0]

    def wr(self, a, data):
        self.uc.mem_write(G + a, data)

    def guest(self, fn, *args):
        """stdcall into guest address fn; returns eax"""
        esp0 = self.rd_reg()
        esp = esp0 - 4 * len(args) - 4
        self.wr(esp, struct.pack('<%dI' % (len(args) + 1), 0, *(a & 0xffffffff for a in args)))
        self.uc.mem_write(self.c + 16, struct.pack('<I', esp))
        self.call('rt_call', self.c, fn)
        if self.code is not None:
            raise SystemExit('stopped: ' + self.log[-1])
        assert self.rd_reg() == esp0, 'stack not balanced'
        return struct.unpack('<I', self.uc.mem_read(self.c, 4))[0]

    def rd_reg(self):
        return struct.unpack('<I', self.uc.mem_read(self.c + 16, 4))[0]

    def native(self, name):
        a = 0x150800
        self.wr(a, name.encode() + b'\0')
        return self.call('rt_native', G + a)

    def method(self, obj, k, *args):
        return self.guest(self.rd(self.rd(obj) + 4 * k), obj, *args)

    def output(self):
        return np.frombuffer(bytes(self.wav[44:]), '<i2').reshape(-1, 2).astype(float)


def fmt(rate, ch, bits, flt=0, ext=0):
    al = ch * bits // 8
    f = struct.pack('<HHIIHHH', 0xfffe if ext else 3 if flt else 1, ch, rate, rate * al, al, bits, 22 if ext else 0)
    return f + (struct.pack('<HI', bits, (1 << ch) - 1) + (FLOAT_GUID if flt else PCM_GUID) if ext else b'')


def encode(x, bits, flt=0):
    if flt:
        return x.astype('<f4').tobytes()
    if bits == 8:
        return np.round(x * 127 + 128).astype('u1').tobytes()
    if bits == 24:
        return np.round(x * 8388607).astype('<i4').view('u1').reshape(-1, 4)[:, :3].tobytes()
    return np.round(x * (2. ** (bits - 1) - 1)).astype('<i%d' % (bits // 8)).tobytes()


class Buffer:
    def __init__(self, m, ds, frames, f, flags=0x18000):
        self.m, self.al = m, struct.unpack_from('<H', f, 12)[0]
        s = m.scratch
        m.wr(s, f)
        m.wr(s + 0x80, struct.pack('<5I16x', 36, flags, frames * self.al, 0, s))
        self.hr = m.method(ds, 3, s + 0x80, s + 0xc0, 0)
        self.o, self.bytes = m.rd(s + 0xc0), frames * self.al

    def __call__(self, k, *a):
        return self.m.method(self.o, k, *a)

    def write(self, at, data, flags=0):
        s = self.m.scratch + 0x100
        assert self(11, at, len(data), s, s + 4, s + 8, s + 12, flags) == 0
        p1, n1, p2, n2 = self.m.rd(s, 4)
        assert n1 + n2 == len(data) and bool(n2) == bool(p2)
        self.m.wr(p1, data[:n1])
        if n2:
            self.m.wr(p2, data[n1:])
        assert self(19, p1, n1, p2, n2) == 0

    def cursors(self):
        s = self.m.scratch + 0x120
        assert self(4, s, s + 4) == 0
        return self.m.rd(s, 2)

    def status(self):
        s = self.m.scratch + 0x130
        assert self(9, s) == 0
        return self.m.rd(s)


def tone(freq, rate, n, level=.5, phase=0):
    return level * np.sin(2 * np.pi * freq * np.arange(n) / rate + phase)


def fit(y, freq):
    """Best sine of this frequency: its level (1 = full scale) and what is left over relative to it, in dB."""
    t = 2 * np.pi * freq * np.arange(len(y)) / RATE
    M = np.stack([np.sin(t), np.cos(t), np.ones(len(y))], 1)
    k = np.linalg.lstsq(M, y / 32768, rcond=None)[0]
    left = y / 32768 - M @ k
    a = np.hypot(k[0], k[1])
    return a, 20 * np.log10(max(np.sqrt(np.mean(left ** 2)), 1e-9) / max(a / 2 ** .5, 1e-9))


FAILED = []


def check(name, ok, text=''):
    print('%-4s %s %s' % ('ok' if ok else 'FAIL', name, text), flush=True)
    if not ok:
        FAILED.append(name)


def main():
    m = Machine(*sys.argv[1:3])
    s = m.scratch
    make = m.native('DSOUND.dll!#1')
    m.wr(s, struct.pack('<4I', 0xDEF00000, 0x47ED9C6D, 0, 0))
    check('GetDeviceID', m.guest(m.native('DSOUND.dll!#9'), s, s + 16) == 0)
    hr = m.guest(make, s + 16, s + 32, 0)
    ds = m.rd(s + 32)
    check('DirectSoundCreate', hr == 0 and ds != 0, '%x' % hr)
    if FAILED:
        raise SystemExit('the sound layer is not linked in, or an earlier table answers for it')
    m.wr(s, struct.pack('<I', 96))
    check('GetCaps', m.method(ds, 4, s) == 0 and m.rd(s + 8) <= 8000 and m.rd(s + 12) >= 48000)
    check('SetCooperativeLevel', m.method(ds, 6, 0x100, 2) == 0)
    m.wr(s + 0x80, struct.pack('<5I16x', 36, 1, 0, 0, 0))
    check('primary buffer', m.method(ds, 3, s + 0x80, s + 0xc0, 0) == 0)
    primary = m.rd(s + 0xc0)
    m.wr(s, fmt(48000, 2, 16))
    check('primary stereo format', m.method(primary, 14, s) == 0)
    m.wr(s, fmt(48000, 6, 16, ext=1))
    check('primary surround format is refused', m.method(primary, 14, s) == 0x88780064)
    check('unknown format is refused', Buffer(m, ds, 100, struct.pack('<HHIIHHH', 2, 2, 48000, 192000, 4, 16, 0)).hr == 0x88780064)
    ms = lambda x: int(x * 1e6)

    def play(b, seconds, loop=1):
        """Run a buffer alone and return what it added to the output."""
        b.cursors()
        at = len(m.output())
        assert b(12, 0, 0, loop) == 0
        end = m.t + ms(1000 * seconds)
        while m.t < end:
            m.t += ms(20)
            b.cursors()
        y = m.output()[at:]
        b(18)
        return y

    # one looped tone per format: a whole number of periods in the buffer, so a click at the loop point shows up in the rest
    for rate, ch, bits, flt, ext, limit in ((48000, 2, 16, 0, 0, -80), (48000, 1, 16, 0, 0, -80), (44100, 2, 16, 0, 0, -80), (22050, 1, 8, 0, 0, -40),
                                            (48000, 2, 32, 1, 1, -80), (48000, 2, 24, 0, 1, -80), (96000, 2, 32, 0, 1, -80), (11025, 2, 16, 0, 0, -80), (48000, 6, 16, 0, 1, -80)):
        n, f = rate if rate < 22050 else rate // 2, 440             # whole periods
        x = np.zeros((n, ch))
        x[:, 0] = tone(f, rate, n, .5)
        if ch > 1:
            x[:, 1] = tone(2 * f, rate, n, .25)
        b = Buffer(m, ds, n, fmt(rate, ch, bits, flt, ext))
        b.write(0, encode(x, bits, flt))
        y = play(b, 1.2 if rate < 22050 else .7)
        (l, dl), (r, dr) = fit(y[:, 0], f), fit(y[:, 1], 2 * f if ch > 1 else f)
        want = .25 if ch > 1 else .5
        check('%d Hz %d ch %d bit%s' % (rate, ch, bits, ' float' if flt else ''), abs(l - .5) < .01 and abs(r - want) < .01 and dl < limit and dr < limit,
              'levels %.4f %.4f, rest %.0f %.0f dB' % (l, r, dl, dr))
        assert b(2) == 0
    # high tones survive the resampling
    x = np.stack([tone(10000, 44100, 22050), tone(16000, 44100, 22050)], 1)
    b = Buffer(m, ds, 22050, fmt(44100, 2, 16))
    b.write(0, encode(x, 16))
    y = play(b, .5)
    (l, dl), (r, dr) = fit(y[:, 0], 10000), fit(y[:, 1], 16000)
    check('10 and 16 kHz at 44100 Hz', abs(l - .5) < .005 and abs(r - .5) < .005 and max(dl, dr) < -75, 'levels %.4f %.4f, rest %.0f %.0f dB' % (l, r, dl, dr))
    b(2)
    # centre and rear loudspeakers of a 5.1 buffer reach both sides
    x = np.zeros((12000, 6))
    x[:, 2], x[:, 4] = tone(440, RATE, 12000, .3), tone(1000, RATE, 12000, .2)
    b = Buffer(m, ds, 12000, fmt(RATE, 6, 16, ext=1))
    b.write(0, encode(x, 16))
    y = play(b, .5)
    v = [fit(y[:, k], f)[0] for k in (0, 1) for f in (440, 1000)]
    check('5.1 downmix', np.allclose(v, [.2121, .1414, .2121, 0], atol=.002), str(np.round(v, 4)))
    b(2)
    # volume, pan, frequency
    n = 12000
    b = Buffer(m, ds, n, fmt(RATE, 2, 16), VOLUME | PAN | FREQ)
    b.write(0, encode(np.stack([tone(440, RATE, n)] * 2, 1), 16))
    check('SetVolume', b(15, -600) == 0 and b(15, 1) != 0)
    a = fit(play(b, .3)[:, 0], 440)[0]
    check('volume -6 dB', abs(a - .5 * 10 ** -.3) < .001, '%.4f' % a)
    b(15, 0), b(16, -1000)
    y = play(b, .3)
    l, r = fit(y[:, 0], 440)[0], fit(y[:, 1], 440)[0]
    check('pan left 10 dB', abs(l - .5) < .001 and abs(r - .5 * 10 ** -.5) < .001, '%.4f %.4f' % (l, r))
    b(16, 0), b(17, 24000)
    a, d = fit(play(b, .4)[:, 0], 220)
    check('frequency halved', abs(a - .5) < .002 and d < -60, '%.4f, rest %.0f dB' % (a, d))
    b(2)
    b = Buffer(m, ds, n, fmt(RATE, 2, 16))
    check('volume without the capability', b(15, -600) == 0x8878001e)
    b(2)
    # one shot: exact samples once, then stopped
    n = 5000
    x = np.stack([tone(700, RATE, n), tone(900, RATE, n)], 1)
    b = Buffer(m, ds, n, fmt(RATE, 2, 16))
    b.write(0, encode(x, 16))
    y = play(b, .3, 0)
    want = np.frombuffer(encode(x, 16), '<i2').reshape(-1, 2)
    check('one shot is exact and ends', np.array_equal(y[:n], want) and not y[n:].any() and b.status() == 0 and b.cursors() == (0, 0))
    b(2)
    # two buffers add up, too loud a sum is limited instead of wrapping
    bs = [Buffer(m, ds, 4800, fmt(RATE, 2, 16)) for _ in range(2)]
    for b in bs:
        b.write(0, encode(np.stack([tone(440 if b is bs[0] else 1000, RATE, 4800, .9)] * 2, 1), 16))
    at = len(m.output())
    bs[0](12, 0, 0, 1)
    y = play(bs[1], .2)
    bs[0](18)
    z = tone(440, RATE, len(y), .9) + tone(1000, RATE, len(y), .9)
    check('two buffers, limited', np.abs(y[:, 0] - np.clip(z * 32767, -32768, 32767)).max() < 3 and np.abs(y).max() > 32760, 'largest error %.1f' % np.abs(y[:, 0] - np.clip(z * 32767, -32768, 32767)).max())
    for b in bs:
        b(2)

    # the way the game does it: half a second in 256-frame blocks up to 45 ms ahead of the write cursor, polled every 20 ms or later
    rng, block = np.random.default_rng(1), 256
    for rate in (44100, 48000):
        ring = rate // 2 + 255 & ~255
        b = Buffer(m, ds, ring, fmt(rate, 2, 16))
        check('stream buffer at %d Hz' % rate, b.bytes == ring * 4)
        b.write(0, bytes(ring * 4))
        b.cursors()
        at = len(m.output())
        b(12, 0, 0, 1)
        idx, sent, t0, last, total, lead = 0, 0, m.t, 0, 0, []
        while m.t - t0 < ms(3000):
            play_, write = (v // 4 for v in b.cursors())
            total += (write - last) % ring
            last = write
            lead.append((total - (m.t - t0) * rate / 1e9, (write - play_) % ring))
            target = (write + int(rate * .045) + 255 & ~255) % ring
            ahead = target - idx
            if ahead >= ring // 2 or ahead < 0:
                ahead = ahead + ring if ahead <= -ring // 2 else 0
            while ahead > 0:
                c = tone(523.25, rate, block, .4, 2 * np.pi * 523.25 * sent * block / rate)
                b.write(idx * 4, encode(np.stack([c, c], 1), 16))
                idx, sent, ahead = (idx + block) % ring, sent + 1, ahead - block
            m.t += ms(rng.integers(15, 26))
        y = m.output()[at:]
        a, d = fit(y[512:-512, 0], 523.25)
        jump = np.abs(np.diff(y[512:-512, 0])).max() / 32768
        lead = np.array(lead)
        check('stream over %d laps' % (len(y) * rate // RATE // ring), abs(a - .4) < .001 and d < -75, 'level %.4f, rest %.0f dB' % (a, d))
        check('stream has no click', jump < .4 * 2 * np.pi * 523.25 / RATE * 1.02, 'largest step %.4f' % jump)
        check('write cursor follows the clock', np.abs(lead[1:, 0]).max() < 300, 'off by %.0f to %.0f frames' % (lead[1:, 0].min(), lead[1:, 0].max()))
        check('play cursor behind the write cursor', lead[8:, 1].min() >= lead[8:, 1].max() - 1 > 0, '%d frames' % lead[-1, 1])
        # the game stops refilling: silence after one lap
        at = len(m.output())
        m.t += ms(1500)
        b.cursors()
        y = m.output()[at:]
        check('a stream nobody refills falls silent', y[:ring - 4096].any() and not y[RATE // 2 + 2048:].any())
        b(18)
    p = b.cursors()
    m.t += ms(100)
    check('stopped cursors stand still', b.cursors() == p and p[0] == p[1])
    check('Lock from the write cursor', b(13, 4000) == 0 and b(11, 0, 1024, s, s + 4, s + 8, s + 12, 1) == 0 and m.rd(s + 4) == 1024)
    check('Release', b(2) == 0 and m.method(primary, 2) == 0 and m.method(ds, 2) == 0)
    if len(sys.argv) > 3:
        open(sys.argv[3], 'wb').write(m.wav)
    print('%.1f s of sound mixed; %s' % (len(m.output()) / RATE, 'FAILED: ' + ', '.join(FAILED) if FAILED else 'all passed'))
    return bool(FAILED)


if __name__ == '__main__':
    sys.exit(main())
