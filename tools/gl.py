"""The PC's OpenGL driver for programs running in the emulator: a 4.3 core context on a hidden window."""
import ctypes as C, os, struct, zlib
from ctypes import wintypes as W
import unicorn.arm64_const as A

XR = [getattr(A, 'UC_ARM64_REG_X%d' % k) for k in range(10)]
SR = [getattr(A, 'UC_ARM64_REG_S%d' % k) for k in range(8)]
KIND = dict(i=C.c_uint32, l=C.c_uint64, f=C.c_float, p=C.c_void_p, P=C.c_void_p, v=None)


def context():
    u, g, gl = C.WinDLL('user32'), C.WinDLL('gdi32'), C.WinDLL('opengl32')
    u.CreateWindowExW.restype = u.GetDC.restype = gl.wglCreateContext.restype = gl.wglGetProcAddress.restype = C.c_void_p
    u.CreateWindowExW.argtypes = [W.DWORD, W.LPCWSTR, W.LPCWSTR, W.DWORD] + [C.c_int] * 4 + [C.c_void_p] * 4
    u.GetDC.argtypes = gl.wglCreateContext.argtypes = [C.c_void_p]
    gl.wglMakeCurrent.argtypes = [C.c_void_p, C.c_void_p]
    gl.wglGetProcAddress.argtypes = [C.c_char_p]
    g.ChoosePixelFormat.argtypes = [C.c_void_p, C.c_void_p]
    g.SetPixelFormat.argtypes = [C.c_void_p, C.c_int, C.c_void_p]
    w = u.CreateWindowExW(0, 'STATIC', 'sporeport', 0x80000000, 0, 0, 64, 64, None, None, None, None)      # never shown
    dc = u.GetDC(w)
    pfd = struct.pack('<HHI20B3I', 40, 1, 0x24, 0, 32, *[0] * 13, 24, 8, 0, 0, 0, 0, 0, 0)
    g.SetPixelFormat(dc, g.ChoosePixelFormat(dc, pfd), pfd)
    old = gl.wglCreateContext(dc)
    gl.wglMakeCurrent(dc, old)
    make = C.WINFUNCTYPE(C.c_void_p, C.c_void_p, C.c_void_p, C.c_void_p)(gl.wglGetProcAddress(b'wglCreateContextAttribsARB'))
    ctx = make(dc, None, (C.c_int * 9)(0x2091, 4, 0x2092, 3, 0x9126, 1, 0x2094, 0, 0))
    if not ctx or not gl.wglMakeCurrent(dc, ctx):
        raise OSError('no OpenGL 4.3 context')
    return gl


class GL:
    def __init__(self, emu):
        self.emu, self.lib, self.fn, self.by_addr, self.shots = emu, context(), {}, {}, 0
        self.dir = os.environ.get('SHOTS', 'build/shots')
        self.every = int(os.environ.get('SHOT_EVERY', 1))
        self.frames = 0
        os.makedirs(self.dir, exist_ok=True)

    def get(self, name, sig):
        if name not in self.fn:
            p = self.lib.wglGetProcAddress(name.encode()) or C.cast(getattr(self.lib, name), C.c_void_p).value
            self.fn[name] = C.WINFUNCTYPE(KIND[sig[0]], *[KIND[k] for k in sig[1:]])(p)
        return self.fn[name]

    def call(self, uc):
        at = uc.reg_read(XR[9])
        f = self.by_addr.get(at)
        if not f:
            name, _, sig = bytes(uc.mem_read(at, 64)).split(b'\0')[0].decode().partition(' ')
            f = self.by_addr[at] = (self.get(name, sig), sig[1:], name)
        fn, sig, name = f
        args, ni, nf, sp = [], 0, 0, None
        for k in sig:
            if k == 'f':
                args.append(struct.unpack('<f', struct.pack('<I', uc.reg_read(SR[nf])))[0])
                nf += 1
                continue
            if ni < 8:
                v = uc.reg_read(XR[ni])
            else:
                sp = sp or uc.reg_read(A.UC_ARM64_REG_SP)
                v = struct.unpack('<Q', uc.mem_read(sp + 8 * (ni - 8), 8))[0]
            ni += 1
            if k == 'i':
                v &= 0xffffffff
            elif k == 'p':
                v = self.emu.host(v)
            elif k == 'P':                          # pointer to one pointer (glShaderSource)
                self.one = (C.c_void_p * 1)(self.emu.host(struct.unpack('<Q', uc.mem_read(v, 8))[0]))
                v = C.addressof(self.one)
            args.append(v)
        r = fn(*args)
        if name == 'glGetString':
            r = 0
        return r or 0

    def present(self, fb, w, h):
        """Save the frame as a picture."""
        self.frames += 1
        if self.frames % self.every:
            return
        px = C.create_string_buffer(w * h * 4)
        self.get('glBindFramebuffer', 'vii')(0x8CA8, fb)
        self.get('glReadBuffer', 'vi')(0x8CE0)
        self.get('glBindBuffer', 'vii')(0x88EB, 0)
        self.get('glPixelStorei', 'vii')(0x0D05, 1)
        self.get('glReadPixels', 'viiiiiip')(0, 0, w, h, 0x1908, 0x1401, C.addressof(px))
        write_png('%s/frame%05d.png' % (self.dir, self.frames), w, h, px.raw)
        self.shots += 1


def write_png(path, w, h, rgba):
    import numpy as np
    a = np.frombuffer(rgba, 'u1').reshape(h, w, 4)[:, :, :3]
    raw = np.concatenate([np.zeros((h, 1), 'u1'), a.reshape(h, w * 3)], 1).tobytes()
    chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 1)) + chunk(b'IEND', b''))
