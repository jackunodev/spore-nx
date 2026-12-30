"""Draw the same scenes with this PC's Direct3D 9 and with runtime/d3d9.c (in the emulator, on this PC's OpenGL), and compare pixels.
usage: d3dtest.py [boot.elf] [part of a scene name ...]    -v lists every result, -w writes pictures of the differences to $SHOTS
Without an .elf the runtime is compiled as a library for this PC (build/d3dtest/port.dll); with one, the ARM64 code runs in the emulator.
Scenes are generators that yield (name, array or value) and run once with each implementation."""
import ctypes as C, hashlib, math, os, struct, sys, time
import numpy as np

f2i = lambda f: struct.unpack('<I', struct.pack('<f', f))[0]

CACHE = 'build/d3dtest_cache'
UNK = ['QueryInterface', 'AddRef', 'Release']
RES = UNK + 'GetDevice SetPrivateData GetPrivateData FreePrivateData SetPriority GetPriority PreLoad GetType'.split()
BASE = RES + 'SetLOD GetLOD GetLevelCount SetAutoGenFilterType GetAutoGenFilterType GenerateMipSubLevels GetLevelDesc'.split()
KINDS = {
    'D3D': UNK + '''RegisterSoftwareDevice GetAdapterCount GetAdapterIdentifier GetAdapterModeCount EnumAdapterModes GetAdapterDisplayMode CheckDeviceType CheckDeviceFormat
        CheckDeviceMultiSampleType CheckDepthStencilMatch CheckDeviceFormatConversion GetDeviceCaps GetAdapterMonitor CreateDevice'''.split(),
    'Device': UNK + '''TestCooperativeLevel GetAvailableTextureMem EvictManagedResources GetDirect3D GetDeviceCaps GetDisplayMode GetCreationParameters SetCursorProperties SetCursorPosition
        ShowCursor CreateAdditionalSwapChain GetSwapChain GetNumberOfSwapChains Reset Present GetBackBuffer GetRasterStatus SetDialogBoxMode SetGammaRamp GetGammaRamp CreateTexture
        CreateVolumeTexture CreateCubeTexture CreateVertexBuffer CreateIndexBuffer CreateRenderTarget CreateDepthStencilSurface UpdateSurface UpdateTexture GetRenderTargetData
        GetFrontBufferData StretchRect ColorFill CreateOffscreenPlainSurface SetRenderTarget GetRenderTarget SetDepthStencilSurface GetDepthStencilSurface BeginScene EndScene Clear
        SetTransform GetTransform MultiplyTransform SetViewport GetViewport SetMaterial GetMaterial SetLight GetLight LightEnable GetLightEnable SetClipPlane GetClipPlane SetRenderState
        GetRenderState CreateStateBlock BeginStateBlock EndStateBlock SetClipStatus GetClipStatus GetTexture SetTexture GetTextureStageState SetTextureStageState GetSamplerState
        SetSamplerState ValidateDevice SetPaletteEntries GetPaletteEntries SetCurrentTexturePalette GetCurrentTexturePalette SetScissorRect GetScissorRect SetSoftwareVertexProcessing
        GetSoftwareVertexProcessing SetNPatchMode GetNPatchMode DrawPrimitive DrawIndexedPrimitive DrawPrimitiveUP DrawIndexedPrimitiveUP ProcessVertices CreateVertexDeclaration
        SetVertexDeclaration GetVertexDeclaration SetFVF GetFVF CreateVertexShader SetVertexShader GetVertexShader SetVertexShaderConstantF GetVertexShaderConstantF
        SetVertexShaderConstantI GetVertexShaderConstantI SetVertexShaderConstantB GetVertexShaderConstantB SetStreamSource GetStreamSource SetStreamSourceFreq GetStreamSourceFreq
        SetIndices GetIndices CreatePixelShader SetPixelShader GetPixelShader SetPixelShaderConstantF GetPixelShaderConstantF SetPixelShaderConstantI GetPixelShaderConstantI
        SetPixelShaderConstantB GetPixelShaderConstantB DrawRectPatch DrawTriPatch DeletePatch CreateQuery'''.split(),
    'Texture': BASE + 'GetSurfaceLevel LockRect UnlockRect AddDirtyRect'.split(),
    'Cube': BASE + 'GetCubeMapSurface LockRect UnlockRect AddDirtyRect'.split(),
    'Volume': BASE + 'GetVolumeLevel LockBox UnlockBox AddDirtyBox'.split(),
    'Surface': RES + 'GetContainer GetDesc LockRect UnlockRect GetDC ReleaseDC'.split(),
    'VolumeLevel': UNK + 'GetDevice SetPrivateData GetPrivateData FreePrivateData GetContainer GetDesc LockBox UnlockBox'.split(),
    'Buffer': RES + 'Lock Unlock GetDesc'.split(),
    'Decl': UNK + 'GetDevice GetDeclaration'.split(),
    'Shader': UNK + 'GetDevice GetFunction'.split(),
    'State': UNK + 'GetDevice Capture Apply'.split(),
    'Query': UNK + 'GetDevice GetType GetDataSize Issue GetData'.split(),
    'Chain': UNK + 'Present GetFrontBufferData GetBackBuffer GetRasterStatus GetDisplayMode GetDevice GetPresentParameters'.split(),
}
INDEX = {k: {n: i for i, n in enumerate(v)} for k, v in KINDS.items()}
NOT_HR = {'AddRef', 'Release', 'SetPriority', 'GetPriority', 'PreLoad', 'GetType', 'SetLOD', 'GetLOD', 'GetLevelCount', 'GetAutoGenFilterType', 'GenerateMipSubLevels', 'GetAvailableTextureMem',
          'ShowCursor', 'GetNumberOfSwapChains', 'GetDataSize', 'GetSoftwareVertexProcessing', 'GetNPatchMode', 'GetAdapterCount', 'GetAdapterModeCount', 'SetCursorPosition', 'SetGammaRamp', 'GetGammaRamp'}


class OUT:
    """An output argument: an interface of this kind, or that many bytes."""
    def __init__(self, what):
        self.what = what


class Ref:
    def __init__(self, api, ptr, kind):
        self.api, self.ptr, self.kind = api, ptr, kind

    def __getattr__(self, name):
        if name not in INDEX[self.kind]:
            raise AttributeError(name)
        return lambda *a: self.api.invoke(self, name, a)


class Api:
    def invoke(self, ref, name, args):
        outs, a = [], []
        for x in args:
            if isinstance(x, OUT):
                n = self.P if isinstance(x.what, str) else x.what
                p = self.put(bytes(n))
                outs.append((p, x.what))
                a.append(p)
            elif isinstance(x, Ref):
                a.append(x.ptr)
            elif x is None:
                a.append(0)
            elif isinstance(x, (bytes, bytearray)):
                a.append(self.put(bytes(x)))
            else:
                a.append(x if isinstance(x, float) else int(x))
        r = self.method(ref.ptr, INDEX[ref.kind][name], a) & 0xffffffff
        bad = r >> 31 and name not in NOT_HR
        if name not in NOT_HR:
            self.hrs.append((name, r if bad else 0))
        if not outs:
            return r
        v = [self.value(p, w) if not bad else None for p, w in outs]
        return v[0] if len(v) == 1 else v

    def value(self, p, what):
        if isinstance(what, str):
            q = int.from_bytes(self.get(p, self.P), 'little')
            return Ref(self, q, what) if q else None
        return self.get(p, what)


class Real(Api):
    P, name = 8, 'Direct3D'

    def __init__(self):
        self.temp, self.protos, self.hrs = [], {}, []
        dll = C.WinDLL('C:/Windows/System32/d3d9.dll')
        dll.Direct3DCreate9.restype = C.c_void_p
        u = C.WinDLL('user32')
        u.CreateWindowExW.restype = C.c_void_p
        u.CreateWindowExW.argtypes = [C.c_uint32, C.c_wchar_p, C.c_wchar_p, C.c_uint32] + [C.c_int] * 4 + [C.c_void_p] * 4
        self.hwnd = u.CreateWindowExW(0, 'STATIC', 'd3dtest', 0x80000000, 0, 0, 640, 480, None, None, None, None)      # never shown
        self.d3d = Ref(self, dll.Direct3DCreate9(32), 'D3D')

    def put(self, data):
        b = C.create_string_buffer(data, max(len(data), 1))
        self.temp.append(b)
        return C.addressof(b)

    def get(self, p, n):
        return C.string_at(p, n)

    def write(self, p, data):
        C.memmove(p, bytes(data), len(data))

    def method(self, this, index, args):
        sig = ''.join('f' if isinstance(x, float) else 'p' for x in args)
        f = self.protos.get(sig)
        if not f:
            f = self.protos[sig] = C.WINFUNCTYPE(C.c_uint32, C.c_void_p, *[C.c_float if k == 'f' else C.c_uint64 for k in sig])
        vt = C.cast(this, C.POINTER(C.POINTER(C.c_void_p)))[0]
        return f(vt[index])(this, *[x if isinstance(x, float) else x & (1 << 64) - 1 if x >= 0 else x & 0xffffffff for x in args])

    def params(self, w, h, fmt, depth):
        return struct.pack('<7I4xQ6I', w, h, fmt, 1, 0, 0, 1, self.hwnd, 1, 1 if depth else 0, depth, 0, 0, 0x80000000)

    def reset_temp(self):
        self.temp = []


class Ours(Api):
    """runtime/*.c without the translated game."""
    P, name = 4, 'port'

    def start(self, size):
        self.hrs = []
        self.fn('rt_init', self.base, size, 0x190f000)
        self.cpu = self.fn('rt_prepare')
        self.arena = self.top = self.fn('gm_pages', 48 << 20) & 0xffffffff
        self.esp, self.hwnd = 0x2f0000, 0x1234
        self.d3d = Ref(self, self.guest(self.address('Direct3DCreate9'), [32]), 'D3D')

    def address(self, name):
        self.write(self.esp + 0x1000, name.encode() + b'\0')
        return self.fn('rt_native', self.base + self.esp + 0x1000) & 0xffffffff

    def guest(self, address, words):
        esp = self.esp
        self.write(esp, struct.pack('<%dI' % (len(words) + 1), 0, *[f2i(x) if isinstance(x, float) else x & 0xffffffff for x in words]))
        self.host_write(self.cpu + 16, struct.pack('<I', esp))
        self.fn('rt_call', self.cpu, address)
        eax, _, _, _, sp = struct.unpack('<5I', self.host_read(self.cpu, 20))
        assert sp == esp + 4 + 4 * len(words), 'method %x took %d bytes of arguments, not %d' % (address, sp - esp - 4, 4 * len(words))
        return eax

    def put(self, data):
        p = self.top
        self.top += len(data) + 31 & ~15
        self.write(p, data)
        return p

    def get(self, p, n):
        return self.host_read(self.base + p, n)

    def write(self, p, data):
        self.host_write(self.base + p, bytes(data))

    def method(self, this, index, args):
        vt = struct.unpack('<I', self.get(this, 4))[0]
        return self.guest(struct.unpack('<I', self.get(vt + 4 * index, 4))[0], [this] + args)

    def params(self, w, h, fmt, depth):
        return struct.pack('<14I', w, h, fmt, 1, 0, 0, 1, self.hwnd, 1, 1 if depth else 0, depth, 0, 0, 0x80000000)

    def reset_temp(self):
        self.top = self.arena


class Emulated(Ours):
    """The ARM64 build in the emulator."""
    def __init__(self, elf):
        os.environ.setdefault('SPORE_USER', 'build/user_d3dtest')
        import unicorn as U, unicorn.arm64_const as A
        from emu import Emulator, G, END, X
        self.U, self.A, self.END, self.X, self.base = U, A, END, X, G
        e = self.e = Emulator(elf, 'build/image.bin', 384 << 20)
        self.uc = e.uc
        e.new = []
        e.thread(e.sym['emu_init'], (), 4 << 20)
        e.cur = e.threads[0]
        self.uc.context_restore(e.cur.ctx)
        self.sp = self.uc.reg_read(A.UC_ARM64_REG_SP)
        self.fn('emu_init')
        self.start(e.size)

    def fn(self, name, *args):                      # a function of the program, by its symbol
        uc, e, A = self.uc, self.e, self.A
        for r, v in zip(self.X, args):
            uc.reg_write(r, v)
        uc.reg_write(A.UC_ARM64_REG_SP, self.sp)
        uc.reg_write(A.UC_ARM64_REG_LR, self.END)
        pc = e.sym[name]
        while pc != self.END:
            try:
                uc.emu_start(pc, self.END)
            except self.U.UcError as x:
                raise SystemExit('crash: %s, %s, in %s from %s' % (x, e.why, e.name(uc.reg_read(A.UC_ARM64_REG_PC)), e.name(uc.reg_read(A.UC_ARM64_REG_LR))))
            if e.code is not None:
                raise SystemExit('the port stopped: %s %s' % (e.code, e.why))
            pc = uc.reg_read(A.UC_ARM64_REG_PC)
        return uc.reg_read(self.X[0])

    def host_read(self, p, n):
        return bytes(self.uc.mem_read(p, n))

    def host_write(self, p, data):
        self.uc.mem_write(p, data)


# What the runtime needs besides itself when it runs inside this process: no game, one thread, OpenGL on a hidden window.
HOST = r"""
#include "runtime.h"
#include "gl.h"
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
const FuncEntry rt_functions[] = {{0, 0}};
const unsigned rt_function_count = 0, rt_import_count = 0;
ImportEntry rt_imports[1];
const uint32_t rt_entry = 0, rt_text_lo = 0, rt_text_hi = 0, rt_image_size = 0x190f000, rt_tls_dir[5] = {0x1720000, 0x172000c, 0x16f3618, 0x13eb0b4, 0};
void f_00f489e0(Cpu *c) { (void)c; }
void f_00600370(Cpu *c) { (void)c; }
void host_log(const char *s) { printf("    %s\n", s); fflush(stdout); }
void host_exit(int code) { printf("    the port stopped: %d\n", code); fflush(stdout); TerminateProcess(GetCurrentProcess(), 3); __builtin_unreachable(); }
uint64_t host_ticks_ns(void) { return GetTickCount64() * 1000000; }
uint64_t host_time_unix(void) { return 1700000000; }
static int locked;
void host_lock(void) { if (locked++) { host_log("lock taken twice"); host_exit(9); } }
void host_unlock(void) { locked--; }
void host_wait(uint64_t t) { (void)t; }
void host_wake(void) {}
void host_yield(void) {}
int host_thread(void (*fn)(void *), void *a, uint32_t s) { (void)fn; (void)a; (void)s; return 0; }
int host_open(const char *p, int m) { (void)p; (void)m; return -1; }
void host_close(int f) { (void)f; }
int64_t host_pread(int f, void *b, uint64_t n, uint64_t at) { (void)f; (void)b; (void)n; (void)at; return -1; }
int64_t host_pwrite(int f, const void *b, uint64_t n, uint64_t at) { (void)f; (void)b; (void)n; (void)at; return -1; }
int64_t host_fsize(int f) { (void)f; return -1; }
int host_ftruncate(int f, uint64_t n) { (void)f; (void)n; return -1; }
int host_stat(const char *p, HostStat *s) { (void)p; (void)s; return -1; }
int host_mkdir(const char *p) { (void)p; return -1; }
int host_remove(const char *p) { (void)p; return -1; }
int host_rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
int host_opendir(const char *p) { (void)p; return -1; }
int host_readdir(int d, char n[512], HostStat *s) { (void)d; (void)n; (void)s; return 0; }
void host_closedir(int d) { (void)d; }
const char *gl_load(void *(*get)(const char *));
static void *(*getter)(const char *);
int host_gl_start(void) { const char *miss = gl_load(getter); if (miss) { host_log(miss); return 0; } return 1; }
void host_gl_present(unsigned fb, int w, int h)      // like the real one it leaves OpenGL in another state
{
    (void)fb; (void)w; (void)h;
    static const unsigned caps[] = {GL_SCISSOR_TEST, GL_BLEND, GL_CULL_FACE, GL_STENCIL_TEST, GL_FRAMEBUFFER_SRGB, GL_POLYGON_OFFSET_FILL};
    for (int i = 0; i < 6; i++) if (i & 1) glEnable(caps[i]); else glDisable(caps[i]);
    glDisable(GL_DEPTH_TEST); glDepthMask(0); glUseProgram(0); glViewport(0, 0, 3, 3); glScissor(0, 0, 1, 1); glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ZERO, GL_ONE); glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    for (int i = 0; i < 4; i++) glColorMaski(i, 0, 0, 0, 0);
    for (int i = 0; i < 31; i++) { glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, 0); glBindSampler(i, 0); }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
__declspec(dllexport) void test_start(uint8_t *mem, void *(*get)(const char *)) { g_mem = mem; getter = get; }
"""


def newest(pattern):
    import glob
    return max(os.path.getmtime(p) for p in glob.glob(pattern))


def build_dll():
    """build/d3dtest/port.dll from the runtime, when something changed."""
    import glob, subprocess
    out, B = 'build/d3dtest', glob.glob('third_party/llvm-mingw/*/bin')[0]
    work = os.environ.get('D3D_SRC', 'runtime')     # another folder with changed copies of d3d9.c, shader.c and shader.h
    os.makedirs(out, exist_ok=True)
    if not os.path.exists(out + '/host.c') or open(out + '/host.c').read() != HOST:
        open(out + '/host.c', 'w').write(HOST)
    files = [p for p in glob.glob('runtime/*.c') if os.path.basename(p)[:-2] not in ('host_emu', 'host_nx', 'host_pc', 'test', 'skin')] + [out + '/host.c']
    objects, changed = [], False
    for p in files:
        if os.path.exists(work + '/' + os.path.basename(p)):
            p = work + '/' + os.path.basename(p)
        o = '%s/%s.o' % (out, os.path.basename(p)[:-2])
        objects.append(o)
        if not os.path.exists(o) or os.path.getmtime(o) < max(os.path.getmtime(p), newest('runtime/*.h'), newest(work + '/*.h')):
            changed = True
            r = subprocess.run([B + '/clang.exe', '-c', '-O1', '-g1', '-std=gnu11', '-Wall', '-Wno-format-truncation', '-Wno-unknown-warning-option', '-msse4.2', '-fno-strict-aliasing', '-ffp-contract=off', '-I' + work, '-Iruntime',
                                '-isystem', 'build/gl_include', *([] if 'host.c' in p else ['-DAPIENTRY=']), p, '-o', o])
            if r.returncode:
                raise SystemExit('compiling %s failed' % p)
    dll = out + '/port.dll'
    if changed or not os.path.exists(dll):
        subprocess.run([B + '/clang.exe', '-shared', '-Wl,--export-all-symbols,--wrap=f_00f489e0,--wrap=f_00600370', *objects, '-lgdi32', '-luser32', '-lwinmm', '-o', dll], check=True)
    return os.path.abspath(dll)


class Native(Ours):
    """The runtime as a library in this process."""
    def __init__(self, size=1 << 30):
        import gl
        self.lib, k = C.CDLL(build_dll()), C.WinDLL('kernel32')
        k.VirtualAlloc.restype, k.VirtualAlloc.argtypes = C.c_void_p, [C.c_void_p, C.c_size_t, C.c_uint32, C.c_uint32]
        self.base = k.VirtualAlloc(None, 1 << 32, 0x2000, 1)
        k.VirtualAlloc(self.base + 0x10000, size - 0x10000, 0x1000, 4)
        ogl = gl.context()
        ogl.wglGetProcAddress.restype = C.c_void_p
        self.get_gl = C.CFUNCTYPE(C.c_void_p, C.c_char_p)(lambda n: ogl.wglGetProcAddress(n) or C.cast(getattr(ogl, n.decode()), C.c_void_p).value)
        self.lib.test_start(C.c_void_p(self.base), self.get_gl)
        self.start(size)

    def fn(self, name, *args):
        f = getattr(self.lib, name)
        f.restype = C.c_uint64
        return f(*[C.c_uint64(x) for x in args])

    def host_read(self, p, n):
        return C.string_at(p, n)

    def host_write(self, p, data):
        C.memmove(p, data, len(data))


# ---------------------------------------------------------------- shaders
compiler = C.WinDLL('C:/Windows/System32/d3dcompiler_47.dll')


def blob(p):
    if not p:
        return b''
    vt = C.cast(p, C.POINTER(C.POINTER(C.c_void_p)))[0]
    r = C.string_at(C.WINFUNCTYPE(C.c_void_p, C.c_void_p)(vt[3])(p), C.WINFUNCTYPE(C.c_size_t, C.c_void_p)(vt[4])(p))
    C.WINFUNCTYPE(C.c_uint32, C.c_void_p)(vt[2])(p)
    return r


memo = {}


def compiled(key, run):
    if key in memo:
        return memo[key]
    path = '%s/%s' % (CACHE, hashlib.sha1(key.encode()).hexdigest())
    if not os.path.exists(path):
        code, err = C.c_void_p(), C.c_void_p()
        r = run(C.byref(code), C.byref(err))
        if r & 0x80000000:
            raise SystemExit('shader: %s\n%s' % (blob(err).decode(), key))
        os.makedirs(CACHE, exist_ok=True)
        open(path, 'wb').write(blob(code))
    memo[key] = open(path, 'rb').read()
    return memo[key]


def hlsl(src, target, flags=0):
    s = src.encode()
    return compiled(target + str(flags) + src, lambda c, e: compiler.D3DCompile(s, C.c_size_t(len(s)), None, None, None, b'main', target.encode(), flags, 0, c, e))


def asm(src):
    s = '\n'.join(x.strip() for x in src.replace(';', '\n').split('\n')).encode()
    return compiled('asm' + src, lambda c, e: compiler.D3DAssemble(s, C.c_size_t(len(s)), None, None, None, 0, c, e))


VS = 'struct V { float4 p : POSITION; float4 c : COLOR0; float4 t : TEXCOORD0; }; V main(V i) { return i; }'
PS_COLOR = 'float4 main(float4 c : COLOR0) : COLOR { return c; }'
PS_TEX = 'sampler2D s : register(s0); float4 main(float4 t : TEXCOORD0) : COLOR { return tex2D(s, t.xy); }'
PS_UV = 'float4 main(float4 t : TEXCOORD0) : COLOR { return t; }'
DECL = [(0, 0, 3, 0, 0, 0), (0, 16, 4, 0, 10, 0), (0, 20, 3, 0, 5, 0)]     # stream, offset, type, method, usage, index
STRIDE = 36
fourcc = lambda s: int.from_bytes(s.encode(), 'little')
# format: (bytes per block, block size, numpy type for reading, channels)
FMT = {21: (4, 1, 'u1', 4), 22: (4, 1, 'u1', 4), 32: (4, 1, 'u1', 4), 33: (4, 1, 'u1', 4), 23: (2, 1, '<u2', 1), 24: (2, 1, '<u2', 1), 25: (2, 1, '<u2', 1), 26: (2, 1, '<u2', 1),
       28: (1, 1, 'u1', 1), 50: (1, 1, 'u1', 1), 51: (2, 1, 'u1', 2), 81: (2, 1, '<u2', 1), 31: (4, 1, '<u4', 1), 35: (4, 1, '<u4', 1), 34: (4, 1, '<u2', 2), 36: (8, 1, '<u2', 4),
       60: (2, 1, 'i1', 2), 63: (4, 1, 'i1', 4), 111: (2, 1, '<f2', 1), 112: (4, 1, '<f2', 2), 113: (8, 1, '<f2', 4), 114: (4, 1, '<f4', 1), 115: (8, 1, '<f4', 2), 116: (16, 1, '<f4', 4),
       fourcc('DXT1'): (8, 4, None, 0), fourcc('DXT2'): (16, 4, None, 0), fourcc('DXT3'): (16, 4, None, 0), fourcc('DXT4'): (16, 4, None, 0), fourcc('DXT5'): (16, 4, None, 0)}
BITS = {23: (11, 5, 5, 6, 0, 5), 25: (15, 1, 10, 5, 5, 5, 0, 5), 24: (10, 5, 5, 5, 0, 5), 26: (12, 4, 8, 4, 4, 4, 0, 4), 31: (30, 2, 20, 10, 10, 10, 0, 10), 35: (30, 2, 20, 10, 10, 10, 0, 10)}


class Ctx:
    """What scenes use: the device `d` and shortcuts. The same calls go to either implementation."""
    def __init__(self, api, w=64, h=64):
        self.api, self.w, self.h = api, w, h
        api.hrs = []
        self.pp = api.put(api.params(w, h, 21, 75))
        self.d = api.d3d.CreateDevice(0, 1, api.hwnd, 0x44, self.pp, OUT('Device'))
        assert self.d, 'no device'

    def begin(self):
        self.api.hrs, self.objects, self.cache = [], [], {}
        self.rng = np.random.default_rng(7)
        self.d.BeginScene()
        self.decl(DECL)

    def end(self):
        d = self.d
        d.EndScene()
        for i in range(16):
            d.SetTexture(i, None)
            d.SetStreamSource(i, None, 0, 0)
            d.SetStreamSourceFreq(i, 1)
        for i in range(4):
            d.SetTexture(257 + i, None)
            if i:
                d.SetRenderTarget(i, None)
        d.SetIndices(None); d.SetVertexShader(None); d.SetPixelShader(None); d.SetVertexDeclaration(None)
        bb = d.GetBackBuffer(0, 0, 0, OUT('Surface'))
        d.SetRenderTarget(0, bb)
        d.SetDepthStencilSurface(None)
        bb.Release()
        left = [(o.kind, r) for o in reversed(self.objects) for r in [o.Release()] if r]
        self.api.hrs = []
        d.Reset(self.pp)
        ok = self.api.hrs[-1][1] == 0
        keep = self.api.get(self.pp, 64)
        self.api.reset_temp()
        self.pp = self.api.put(keep)
        return left, ok

    def own(self, o):
        if o:
            self.objects.append(o)
        return o

    def make(self, what, *a):
        kind = {'CreateTexture': 'Texture', 'CreateCubeTexture': 'Cube', 'CreateVolumeTexture': 'Volume', 'CreateRenderTarget': 'Surface', 'CreateDepthStencilSurface': 'Surface',
                'CreateOffscreenPlainSurface': 'Surface', 'CreateVertexBuffer': 'Buffer', 'CreateIndexBuffer': 'Buffer'}[what]
        return self.own(getattr(self.d, what)(*a, OUT(kind), None))

    def rt(self, w=0, h=0, fmt=21, slot=0, clear=0xff000000):
        s = self.make('CreateRenderTarget', w or self.w, h or self.h, fmt, 0, 0, 0)
        self.d.SetRenderTarget(slot, s)
        if clear is not None:
            self.d.Clear(0, None, 1, clear, 1.0, 0)
        return s

    def depth(self, w=0, h=0, fmt=75):
        s = self.make('CreateDepthStencilSurface', w or self.w, h or self.h, fmt, 0, 0, 0)
        self.d.SetDepthStencilSurface(s)
        self.d.Clear(0, None, 6 if fmt == 75 else 2, 0, 1.0, 0)
        return s

    def decl(self, els):
        data = b''.join(struct.pack('<HHBBBB', *e) for e in els) + struct.pack('<HHBBBB', 0xff, 0, 17, 0, 0, 0)
        o = self.cache.get(data)
        if not o:
            o = self.cache[data] = self.own(self.d.CreateVertexDeclaration(data, OUT('Decl')))
        self.d.SetVertexDeclaration(o)

    def vs(self, src=VS, target='vs_2_0', flags=0):
        code = src if isinstance(src, bytes) else asm(src) if src.lstrip().startswith('vs_') else hlsl(src, target, flags)
        o = self.cache.get(code) or self.own(self.d.CreateVertexShader(code, OUT('Shader')))
        self.cache[code] = o
        self.d.SetVertexShader(o)
        return o

    def ps(self, src=PS_COLOR, target='ps_2_0', flags=0):
        code = src if isinstance(src, bytes) else asm(src) if src.lstrip().startswith('ps_') else hlsl(src, target, flags)
        o = self.cache.get(code) or self.own(self.d.CreatePixelShader(code, OUT('Shader')))
        self.cache[code] = o
        self.d.SetPixelShader(o)
        return o

    def rs(self, *kv):
        for k, v in zip(kv[::2], kv[1::2]):
            self.d.SetRenderState(k, f2i(v) if isinstance(v, float) else v)

    def ss(self, i, *kv):
        for k, v in zip(kv[::2], kv[1::2]):
            self.d.SetSamplerState(i, k, f2i(v) if isinstance(v, float) else v)

    def vc(self, first, *f):
        self.d.SetVertexShaderConstantF(first, struct.pack('<%df' % len(f), *f), len(f) // 4)

    def pc(self, first, *f):
        self.d.SetPixelShaderConstantF(first, struct.pack('<%df' % len(f), *f), len(f) // 4)

    # vertices: (x, y, z, w, colour, u, v, s, q)
    @staticmethod
    def verts(vs):
        return b''.join(struct.pack('<4fI4f', *v) for v in vs)

    def quad(self, x0=0, y0=0, x1=None, y1=None, z=0.5, color=0xffffffff, uv=(0, 0, 1, 1), s=0., q=1., half=0.5, w=1., W=0, H=0):
        """Two triangles over the pixels x0..x1, y0..y1 (moved by half a pixel so that they cover them exactly)."""
        W, H = W or self.w, H or self.h
        x1, y1 = W if x1 is None else x1, H if y1 is None else y1
        fx, fy = lambda x: ((x - half) * 2 / W - 1) * w, lambda y: (1 - (y - half) * 2 / H) * w
        c = color if isinstance(color, (list, tuple)) else [color] * 4
        v = [(fx(x), fy(y), z * w, w, c[i], uv[a], uv[b], s, q) for i, (x, y, a, b) in enumerate(((x0, y0, 0, 1), (x1, y0, 2, 1), (x0, y1, 0, 3), (x1, y1, 2, 3)))]
        self.d.DrawPrimitiveUP(5, 2, self.verts(v), STRIDE)

    def buffer(self, data, index=0, usage=0, pool=1, fvf=0):
        """Vertex buffer, or index buffer when `index` is a format."""
        b = self.make('CreateIndexBuffer', len(data), usage, index, pool) if index else self.make('CreateVertexBuffer', len(data), usage, fvf, pool)
        self.fill(b, data)
        return b

    def fill(self, b, data, at=0, flags=0, n=None):
        p = b.Lock(at, len(data) if n is None else n, OUT(self.api.P), flags)
        self.api.write(int.from_bytes(p, 'little'), data)
        b.Unlock()

    def lock(self, o, *a, flags=0, rect=None):
        r = o.LockRect(*a, OUT(4 + self.api.P + (4 if self.api.P == 8 else 0)), rect, flags)
        return (struct.unpack('<ixxxxQ', r) if self.api.P == 8 else struct.unpack('<iI', r)) if r else None

    def put_level(self, o, a, data, w, h, fmt, rect=None, flags=0):
        """`a`: () surface, (level,) texture, (face, level) cube. `data` has tightly packed rows."""
        by, bl, _, _ = FMT[fmt]
        pitch, p = self.lock(o, *a, rect=rect, flags=flags)
        n, rows = (w + bl - 1) // bl * by, (h + bl - 1) // bl
        for y in range(rows):
            self.api.write(p + y * pitch, data[y * n:(y + 1) * n])
        o.UnlockRect(*a)

    def get_level(self, o, a, w, h, fmt, flags=0x10):
        by, bl, ty, ch = FMT[fmt]
        pitch, p = self.lock(o, *a, flags=flags)
        n, rows = (w + bl - 1) // bl * by, (h + bl - 1) // bl
        raw = b''.join(self.api.get(p + y * pitch, n) for y in range(rows))
        o.UnlockRect(*a)
        return unpack(raw, w, h, fmt)

    def random_level(self, w, h, fmt, smooth=False):
        by, bl, ty, ch = FMT[fmt]
        n = (w + bl - 1) // bl * ((h + bl - 1) // bl) * by
        if ty and ty[1] == 'f':
            v = (self.rng.random(n // int(ty[-1])) * 3 - 1).astype(ty)
            return v.tobytes()
        if ty == 'i1':
            return (self.rng.integers(-127, 128, n)).astype('i1').tobytes()
        return self.rng.integers(0, 256, n).astype('u1').tobytes()

    def tex(self, w=16, h=16, fmt=21, levels=1, usage=0, pool=1, data=None):
        t = self.make('CreateTexture', w, h, levels, usage, fmt, pool)
        full = max(w, h).bit_length() if not levels else levels
        for i in range(full if data is not False else 0):
            lw, lh = max(1, w >> i), max(1, h >> i)
            self.put_level(t, (i,), data[i] if isinstance(data, (list, tuple)) else data or self.random_level(lw, lh, fmt), lw, lh, fmt)
        return t

    def grab(self, s=None):
        """The pixels of a render target (the current one by default) through a system memory copy."""
        mine = s is None
        if mine:
            s = self.d.GetRenderTarget(0, OUT('Surface'))
        fmt, _, _, _, _, _, w, h = struct.unpack('<8I', s.GetDesc(OUT(32)))
        m = self.d.CreateOffscreenPlainSurface(w, h, fmt, 2, OUT('Surface'), None)
        self.d.GetRenderTargetData(s, m)
        r = self.get_level(m, (), w, h, fmt)
        m.Release()
        if mine:
            s.Release()
        return r


def unpack(raw, w, h, fmt):
    by, bl, ty, ch = FMT[fmt]
    if not ty:
        return np.frombuffer(raw, 'u1').reshape(-1, by)
    a = np.frombuffer(raw, ty)
    if fmt in BITS:
        b = BITS[fmt]
        return np.stack([a >> s & (1 << n) - 1 for s, n in zip(b[::2], b[1::2])], 1).astype('i4').reshape(h, w, len(b) // 2)
    a = a.reshape(h, w, ch)
    return a[:, :, :3] if fmt in (22, 33) else a


def diff(a, b, name):
    """Largest difference and number of pixels over the tolerance. A name ending in ~N allows N steps."""
    tol = float(name.rsplit('~', 1)[1]) if '~' in name else 1
    if not isinstance(a, np.ndarray):
        return (0, 0) if a == b else ('%s / %s' % (str(a)[:300], str(b)[:300]), 1)
    if a.shape != b.shape:
        return 'shapes %s %s' % (a.shape, b.shape), 1
    if a.dtype.kind == 'f':
        a, b = [np.where(q > 3e38, np.inf, np.where(q < -3e38, -np.inf, q)) for q in (a.astype('f8'), b.astype('f8'))]     # the port's largest number stands for infinity
        same = (a == b) | (np.isnan(a) & np.isnan(b))
        with np.errstate(all='ignore'):
            d = np.where(same, 0, np.abs(a - b) / np.maximum(1, np.maximum(np.abs(a), np.abs(b))))
        d = np.where(np.isnan(d), 1e9, d) * 1000
    else:
        d = np.abs(a.astype('i8') - b.astype('i8'))
    return float(d.max()) if d.size else 0, int((d.reshape(d.shape[0] * d.shape[1], -1).max(1) > tol).sum()) if d.ndim > 1 else int((d > tol).sum())


SCENES = []
OFFERED = {}                                        # (usage, resource type, format): what this PC's Direct3D offers


def look_up(real, port):
    """What each implementation offers. The port may offer less, not more."""
    fm = [21, 22, 32, 33, 23, 24, 25, 26, 28, 50, 51, 81, 31, 35, 34, 36, 60, 63, 111, 112, 113, 114, 115, 116, 75, 77, 80, 101, 102, 20, 41, 52, 61, 62, 67, 117] + [fourcc(x) for x in ('DXT1', 'DXT2', 'DXT3', 'DXT4', 'DXT5', 'ATI1', 'ATI2', 'INTZ', 'DF16', 'DF24', 'RAWZ', 'NULL', 'NVDB', 'RESZ')]
    for u, n in (0, 'texture'), (1, 'target'), (2, 'depth'), (0x400, 'generated levels'), (0x20000, 'filter'), (0x10000, 'read sRGB'), (0x40000, 'write sRGB'), (0x80000, 'blend'), (0x100000, 'vertex texture'):
        more, less = [], []
        for f in fm:
            for k in (1, 3, 4, 5) if u < 3 else (3,):
                a, b = [not x.d3d.CheckDeviceFormat(0, 1, 22, u, k, f) >> 31 for x in (real, port)]
                OFFERED[u, k, f] = a
                if a != b:
                    (more if b else less).append(fname(f) + {1: ' surface', 3: '', 4: ' volume', 5: ' cube'}[k])
        if more or less:
            print('%s: the port also offers %s; does not offer %s' % (n, ', '.join(more) or 'nothing', ', '.join(less) or 'nothing'))


def scene(f):
    SCENES.append(f)
    return f


# ---------------------------------------------------------------- scenes: drawing
@scene
def clear_viewport_scissor(t):
    d = t.d
    s = t.rt(clear=0x80402010)
    yield 'clear', t.grab()
    d.SetViewport(struct.pack('<4I2f', 10, 6, 30, 40, 0., 1.))
    d.Clear(0, None, 1, 0xff112233, 1.0, 0)
    yield 'viewport', t.grab()
    d.Clear(2, struct.pack('<8i', 0, 0, 15, 20, 20, 30, 64, 64), 1, 0xffff0080, 1.0, 0)
    yield 'rects', t.grab()
    d.SetScissorRect(struct.pack('<4i', 12, 8, 33, 21))
    d.Clear(0, None, 1, 0x00ff00ff, 1.0, 0)
    yield 'scissor off', t.grab()
    t.rs(174, 1, 168, 3)
    d.Clear(0, None, 1, 0xff00ff00, 1.0, 0)
    yield 'scissor on, colour mask', t.grab()
    t.rs(168, 15); t.vs(); t.ps(); t.rs(7, 0)
    t.quad(color=[0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff])
    yield 'draw in viewport and scissor', t.grab()
    t.rs(174, 0)
    t.quad(-10, -20, 90, 90, color=0x80808080)
    yield 'draw clipped by viewport', t.grab()
    v = d.GetViewport(OUT(24))
    d.SetRenderTarget(0, s)
    yield 'viewport after SetRenderTarget', (v, d.GetViewport(OUT(24)), d.GetScissorRect(OUT(16)))


def random_tris(t, n, big=1.4):
    r = t.rng
    v = []
    for i in range(3 * n):
        w = float(r.uniform(.5, 2))
        v.append((float(r.uniform(-big, big)) * w, float(r.uniform(-big, big)) * w, float(r.uniform(0, 1)) * w, w, int(r.integers(1 << 32)), *[float(x) for x in r.uniform(-1, 2, 3)], 1.))
    return v


@scene
def triangles(t):
    d = t.d
    t.vs(); t.ps(); t.rs(22, 1, 7, 0)
    data = t.verts(random_tris(t, 8))
    vb = t.buffer(data)
    ix = [int(x) for x in t.rng.permutation(24)]
    ib, ib32 = t.buffer(struct.pack('<24H', *ix), 101), t.buffer(struct.pack('<24I', *ix), 102)
    for name, prim, n in ('list', 4, 5), ('strip', 5, 9), ('fan', 6, 9), ('line list', 2, 9), ('line strip', 3, 9):
        d.SetStreamSource(0, vb, 0, STRIDE)
        d.SetIndices(ib)
        t.rt()
        d.DrawPrimitive(prim, 1, n)
        yield name, t.grab()
        t.rt()
        d.DrawIndexedPrimitive(prim, 0, 0, 24, 2, n)
        yield 'indexed ' + name, t.grab()
        t.rt()
        d.DrawPrimitiveUP(prim, n, data, STRIDE)
        yield 'UP ' + name, t.grab()
        t.rt()
        d.DrawIndexedPrimitiveUP(prim, 3, 21, n, struct.pack('<24H', *[max(3, i) for i in ix]), 101, data, STRIDE)
        yield 'indexed UP ' + name, t.grab()
    d.SetStreamSource(0, vb, 0, STRIDE)
    t.rt()
    d.SetIndices(ib32)
    d.DrawIndexedPrimitive(4, 0, 0, 24, 6, 3)
    yield '32 bit indices', t.grab()
    t.rt()
    d.SetStreamSource(0, vb, 3 * STRIDE, STRIDE)
    d.SetIndices(t.buffer(struct.pack('<9H', *range(9)), 101))
    d.DrawIndexedPrimitive(4, 2, 0, 9, 0, 3)
    yield 'base vertex and stream offset', t.grab()
    for mode in 1, 2:
        t.rt(); t.rs(9, mode)
        d.DrawPrimitive(4, 0, 4); d.DrawPrimitive(5, 3, 5); d.DrawPrimitive(6, 0, 6)
        yield 'shade mode %d' % mode, t.grab()
    t.rt(); t.rs(8, 2)
    d.DrawPrimitive(4, 0, 4)
    yield 'wire frame', t.grab()


@scene
def placement(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    d.SetTexture(0, t.tex(64, 64))
    t.rt()
    t.quad()
    yield 'texels to pixels', t.grab()
    t.rt()
    t.quad(half=0.)
    yield 'half a pixel off', t.grab()
    for f in 1, 2:
        t.ss(0, 5, f, 6, f)
        t.rt()
        t.quad(5, 9, 5 + 64, 9 + 64)
        yield 'moved, filter %d' % f, t.grab()
        t.rt()
        t.quad(3, 4, 40, 61)
        yield 'scaled, filter %d' % f, t.grab()
    t.ps()
    for h in 0., .25, .5, .75, .49, .51, 1.:
        t.rt()
        t.quad(10, 10, 20, 20, half=h)
        yield 'edges %g' % h, t.grab()
    t.rt()
    d.SetViewport(struct.pack('<4I2f', 11, 7, 20, 30, 0., 1.))
    t.ps(PS_TEX)
    t.quad(0, 0, 20, 30, W=20, H=30, uv=(0, 0, 20 / 64, 30 / 64))
    yield 'in a viewport', t.grab()
    t.ps('float4 main(float2 p : VPOS, float4 t : TEXCOORD0) : COLOR { return float4(p / 64, frac(p.x / 2), 1); }', 'ps_3_0')
    t.vs(target='vs_3_0')
    t.quad(0, 0, 20, 30, W=20, H=30)
    yield 'vPos', t.grab()


@scene
def points(t):
    d = t.d
    v = t.verts([(-.5, -.5, .5, 1, 0xffff0000, 0, 0, 0, 1), (.25, .3, .5, 1, 0xff00ff00, 0, 0, 0, 1), (.5, -.25, .5, 1, 0xff0000ff, 0, 0, 0, 1)])
    t.rs(7, 0, 22, 1)
    t.vs(); t.ps(); t.rt()
    d.DrawPrimitiveUP(1, 3, v, STRIDE)
    yield 'plain', t.grab()
    t.rs(154, 6.)
    d.DrawPrimitiveUP(1, 3, v, STRIDE)
    yield 'size state', t.grab()
    t.rt()
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; float4 t : TEXCOORD0; float s : PSIZE; }; V main(float4 p : POSITION, float4 c : COLOR0) { V o; o.p = p; o.c = c; o.t = 0; o.s = 9; return o; }')
    d.DrawPrimitiveUP(1, 3, v, STRIDE)
    yield 'size from shader', t.grab()
    t.rs(156, 1); t.ps(PS_UV); t.rt()
    d.DrawPrimitiveUP(1, 3, v, STRIDE)
    yield 'sprites', t.grab()
    t.rs(166, 5.); t.rt()
    d.DrawPrimitiveUP(1, 3, v, STRIDE)
    yield 'largest size', t.grab()


# ---------------------------------------------------------------- scenes: output merging
SLOPE = [(-1, 1, 0, 1, 0xff2040ff, 0, 0, 0, 1), (1, 1, 1, 1, 0xff2040ff, 0, 0, 0, 1), (-1, -1, 0, 1, 0xff2040ff, 0, 0, 0, 1), (1, -1, 1, 1, 0xff2040ff, 0, 0, 0, 1)]     # depth 0 to 1 from left to right


@scene
def depth(t):
    d = t.d
    t.vs(); t.ps(); t.rs(22, 1)
    for fmt in 75, 77, 80:
        t.rt(); t.depth(fmt=fmt)
        d.DrawPrimitiveUP(4, 20, t.verts(random_tris(t, 20)), STRIDE)
        yield 'format %d' % fmt, t.grab()
    for f in range(1, 9):
        t.rt(); d.Clear(0, None, 3, 0xff000000, .5, 0)
        t.rs(23, 8)
        t.quad(0, 0, 32, 64, z=.25, color=0xff0000ff)
        t.rs(23, f)
        t.quad(0, 0, 64, 32, z=.25, color=0xffff0000)
        t.quad(16, 8, 64, 64, z=.5, color=0xff00ff00)
        t.quad(40, 0, 50, 64, z=.75, color=0xffffff00)
        yield 'func %d' % f, t.grab()
    t.rs(23, 4, 14, 0)
    t.rt(); d.Clear(0, None, 3, 0xff000000, 1.0, 0)
    t.quad(0, 0, 32, 64, z=.25, color=0xff0000ff)
    t.quad(z=.5, color=0xff00ff00)
    yield 'no write', t.grab()
    d.Clear(0, None, 2, 0, .3, 0)                   # clears although writing is off
    t.quad(z=.4, color=0xffff0000)
    t.quad(0, 0, 64, 10, z=.2, color=0xffffffff)
    yield 'clear with writing off', t.grab()
    t.rs(14, 1, 7, 0)
    t.quad(0, 0, 9, 64, z=.9, color=0xffaaaaaa)
    t.rs(7, 1)
    t.quad(z=.28, color=0xff123456)
    yield 'test off', t.grab()
    t.rt(); d.Clear(0, None, 3, 0xff000000, 1.0, 0)
    d.SetViewport(struct.pack('<4I2f', 0, 0, 64, 64, .25, .5))
    t.quad(z=.5)
    d.SetViewport(struct.pack('<4I2f', 0, 0, 64, 64, 0., 1.))
    t.quad(0, 0, 64, 20, z=.37, color=0xffff0000)
    t.quad(0, 20, 64, 40, z=.38, color=0xff00ff00)
    yield 'depth range', t.grab()
    t.rt(); d.Clear(0, None, 3, 0xff000000, 1.0, 0)
    t.quad(z=-.1, color=0xffff0000); t.quad(0, 0, 30, 30, z=1.1, color=0xff00ff00)
    t.quad(0, 0, 10, 10, z=0., color=0xffffffff); t.quad(50, 0, 60, 10, z=1., color=0xffff00ff)
    yield 'near and far', t.grab()
    t.rt(); d.SetDepthStencilSurface(None)
    t.quad(z=1.); t.quad(0, 0, 20, 20, z=.9, color=0xffff0000)
    yield 'no depth buffer', t.grab()


@scene
def depth_bias(t):
    d = t.d
    t.vs(); t.ps(); t.rs(22, 1)
    for fmt in 75, 80:
        t.rt(); t.depth(fmt=fmt)
        for i in range(8):
            t.rs(195, 0)
            t.quad(0, 8 * i, 64, 8 * i + 8, z=.5, color=0xff404040)
            for k in range(8):                      # how much bias makes a surface win against one a little nearer
                t.rs(195, -(k + 1) * 2. ** -(i + 6))
                t.quad(8 * k, 8 * i, 8 * k + 8, 8 * i + 8, z=.5 + 4.5 * 2. ** -(i + 6), color=0xffffffff)
        yield 'constant, format %d' % fmt, t.grab()
        t.rt(); t.depth(fmt=fmt)
        t.rs(195, 0)
        d.DrawPrimitiveUP(5, 2, t.verts(SLOPE), STRIDE)
        for k in range(8):
            t.rs(175, -(k + 1) * .25)
            hi, lo = 1 - k / 4, .75 - k / 4
            d.DrawPrimitiveUP(5, 2, t.verts([(-1, hi, .02, 1, 0xffffffff, 0, 0, 0, 1), (1, hi, 1.02, 1, 0xffffffff, 0, 0, 0, 1), (-1, lo, .02, 1, 0xffffffff, 0, 0, 0, 1), (1, lo, 1.02, 1, 0xffffffff, 0, 0, 0, 1)]), STRIDE)
        t.rs(175, 0)
        yield 'slope, format %d' % fmt, t.grab()


@scene
def cull(t):
    d = t.d
    t.vs(); t.ps(); t.rs(7, 0)
    data = t.verts(random_tris(t, 12, .9))
    for m in 1, 2, 3:
        t.rt(); t.rs(22, m)
        d.DrawPrimitiveUP(4, 12, data, STRIDE)
        yield 'list %d' % m, t.grab()
        t.rt()
        d.DrawPrimitiveUP(5, 20, data, STRIDE)
        yield 'strip %d' % m, t.grab()


@scene
def alpha_test(t):
    t.vs(); t.ps(); t.rs(7, 0, 22, 1, 15, 1)
    for ref in 0, 128, 255, 0x1ff:
        for f in range(1, 9):
            t.rt()
            t.rs(24, ref, 25, f)
            t.quad(color=[0x00ff0000, 0xff00ff00, 0x000000ff, 0xffffffff])
            t.quad(8, 8, 24, 24, color=0x80ffffff)
            yield 'ref %d func %d' % (ref, f), t.grab()


@scene
def blending(t):
    t.vs(); t.ps(); t.rs(7, 0, 22, 1)
    base = [0x20ff4000, 0xe0104080, 0x80f0f0f0, 0x00203040]
    top = [0xff804020, 0x80ffffff, 0x4000ff80, 0x10c0a0ff]
    t.rt(32, 32)

    def draw():
        t.rs(27, 0); t.quad(color=base)
        t.rs(27, 1); t.quad(color=top)
        return t.grab()
    t.rs(193, 0x60a0c0e0)
    for s in range(1, 16):
        t.rs(19, s, 20, 1); yield 'source %d' % s, draw()
        if s not in (11, 12, 13):
            t.rs(19, 1, 20, s); yield 'destination %d' % s, draw()
    for op in range(1, 6):
        t.rs(19, 5, 20, 6, 171, op); yield 'op %d' % op, draw()
        t.rs(19, 2, 20, 2, 171, op); yield 'op %d of ones' % op, draw()
    t.rs(206, 1)
    for s, e, op in (1, 2, 1), (2, 6, 1), (5, 6, 2), (2, 2, 3), (2, 2, 4), (2, 2, 5), (14, 15, 1), (7, 8, 1), (11, 1, 1):
        t.rs(19, 5, 20, 6, 171, 1, 207, s, 208, e, 209, op); yield 'separate alpha %d %d %d' % (s, e, op), draw()
    t.rs(206, 0, 19, 5, 20, 6)
    for m in 1, 2, 4, 8, 7, 0:
        t.rs(168, 15); t.rt(32, 32, clear=0x11223344); t.rs(168, m, 27, 1)
        t.quad(color=top)
        yield 'write mask %d' % m, t.grab()
    t.rs(168, 15)
    for fmt in 22, 23, 25, 113, 116, 114, 112, 36, 31, 34, 111, 115:
        if not OFFERED[1, 1, fmt]:
            continue
        t.rt(32, 32, fmt, clear=0x40206080)
        yield 'clear format %d' % fmt, t.grab()
        t.quad(color=top)
        yield 'format %d~%s' % (fmt, 8 if fmt in (34, 36) else 1), t.grab()


@scene
def stencil(t):
    d = t.d
    t.vs(); t.ps(); t.rs(22, 1, 7, 1)

    def show():                                     # the stencil value, one bit at a time
        t.rt()
        t.rs(52, 1, 53, 1, 54, 1, 55, 1, 56, 3, 185, 0, 7, 0, 27, 1, 19, 2, 20, 2, 22, 1, 59, 0)
        for b in range(8):
            t.rs(57, 1 << b, 58, 1 << b)
            t.quad(color=1 << b | 0xff000000)
        t.rs(27, 0, 7, 1, 58, 0xffffffff, 59, 0xffffffff, 57, 0)
        return t.grab()
    for op in range(1, 9):
        for start in 0, 1, 255:
            t.rt(); t.depth(); d.Clear(0, None, 6, 0, .5, start)
            t.rs(52, 1, 56, 5, 57, 1, 58, 0xff, 53, op, 54, 9 - op, 55, op, 59, 0xff)
            t.quad(0, 0, 40, 40, z=.2); t.quad(20, 0, 64, 64, z=.7); t.quad(0, 30, 64, 50, z=.4)
            yield 'op %d from %d' % (op, start), show()
    for f in range(1, 9):
        t.rt(); t.depth(); d.Clear(0, None, 6, 0, 1.0, 0x35)
        t.rs(52, 1, 56, f, 57, 0x135, 58, 0x3f, 55, 3, 53, 7, 59, 0xf0)
        t.quad(0, 0, 40, 40)
        t.rs(57, 0x1f)
        t.quad(20, 20, 64, 64)
        yield 'func %d' % f, show()
    data = t.verts(random_tris(t, 12, .9))
    for c in 1, 2, 3:
        t.rt(); t.depth(); d.Clear(0, None, 6, 0, .5, 5)
        t.rs(52, 1, 185, 1, 22, c, 56, 8, 57, 9, 53, 1, 54, 2, 55, 7, 186, 5, 187, 3, 188, 8, 189, 8)
        d.DrawPrimitiveUP(4, 12, data, STRIDE)
        t.rs(189, 2, 56, 5)
        d.DrawPrimitiveUP(4, 12, data, STRIDE)
        yield 'two sided, cull %d' % c, show()
    t.rt(); t.rs(59, 0x0f, 52, 1)
    d.Clear(0, None, 4, 0, 1.0, 0xff)
    yield 'clear with mask', show()


@scene
def srgb(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    r = np.arange(256).reshape(16, 16)
    ramp = np.stack([r, 255 - r, r * 0 + 128, r], 2).astype('u1')
    x, y = t.tex(16, 16, 21, data=ramp.tobytes()), t.tex(16, 16, fourcc('DXT1'))
    for r in 0, 1:
        for w in 0, 1:
            t.rs(194, w); t.ss(0, 11, r)
            for n, q in ('8888', x), ('DXT1', y):
                d.SetTexture(0, q)
                t.rt(16, 16, clear=0xff406080)
                yield 'clear, write %d' % w, t.grab()
                t.quad(W=16, H=16)
                yield '%s read %d write %d' % (n, r, w), t.grab()
            t.rt(16, 16, clear=0xff406080)
            t.rs(27, 1, 19, 5, 20, 6)
            d.SetTexture(0, x)
            t.quad(W=16, H=16)
            t.rs(27, 0)
            yield 'blend read %d write %d~2' % (r, w), t.grab()
    t.ss(0, 11, 0)
    t.rt(16, 16, 113)
    t.quad(W=16, H=16)
    yield 'write to a float target', t.grab()
    t.rs(194, 0); t.ss(0, 11, 1)
    for f in 22, 23, 24, 25, 26, 50, 51, 28, fourcc('DXT3'), fourcc('DXT5'), 113:
        d.SetTexture(0, t.tex(16, 16, f)); t.rt(16, 16, 116); t.quad(W=16, H=16)
        yield 'read format %s~8' % fname(f), t.grab()
    s = t.rt(16, 16); t.rs(194, 1)
    d.ColorFill(s, None, 0xff406080)
    yield 'ColorFill', t.grab()


# ---------------------------------------------------------------- scenes: textures
TEXTURE_FORMATS = [21, 22, 32, 33, 23, 24, 25, 26, 28, 50, 51, 81, 31, 35, 34, 36, 60, 63, 111, 112, 113, 114, 115, 116] + [fourcc('DXT%d' % k) for k in range(1, 6)]
fname = lambda f: str(f) if f < 1000 else f.to_bytes(4, 'little').decode()


@scene
def texture_formats(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    for f in TEXTURE_FORMATS:
        if not OFFERED[0, 3, f]:
            continue
        x = t.tex(16, 16, f)
        d.SetTexture(0, x)
        t.ss(0, 5, 1, 6, 1)
        t.rt(16, 16, 116)
        t.quad(W=16, H=16)
        yield 'point %s~%s' % (fname(f), 9 if f > 1000 else 1), t.grab()
        t.rt(64, 64, 116)
        t.ss(0, 5, 2, 6, 2)
        t.quad()
        yield 'linear %s~%s' % (fname(f), 9 if f > 1000 else 4), t.grab()
        yield 'read back %s' % fname(f), t.get_level(x, (0,), 16, 16, f)
    for f in 21, 23, 50, fourcc('DXT1'), fourcc('DXT5'):      # odd sizes, all levels
        x = t.tex(20 if f > 1000 else 13, 12 if f > 1000 else 7, f, 0)
        d.SetTexture(0, x); t.ss(0, 5, 1, 6, 1, 7, 1)
        for lv in range(4):
            t.ss(0, 9, lv)
            t.rt(32, 32); t.quad(W=32, H=32)
            yield 'odd size %s level %d' % (fname(f), lv), t.grab()
        yield 'levels', (x.GetLevelCount(), x.GetLevelDesc(1, OUT(32)))
        t.ss(0, 9, 0)


@scene
def partial_locks(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    for f, pool, usage in (21, 1, 0), (fourcc('DXT5'), 1, 0), (50, 0, 0x200), (21, 0, 0x200):
        x = t.tex(32, 32, f, 1, usage, pool)
        d.SetTexture(0, x)
        t.rt(32, 32); t.quad(W=32, H=32)
        t.put_level(x, (0,), t.random_level(8, 12, f), 8, 12, f, rect=struct.pack('<4i', 4, 8, 12, 20))
        t.quad(W=32, H=32)
        yield 'part of %s' % fname(f), t.grab()
        if usage:
            t.put_level(x, (0,), t.random_level(32, 32, f), 32, 32, f, flags=0x2000)
            t.quad(W=32, H=32)
            yield 'discard %s' % fname(f), t.grab()
        else:
            t.put_level(x, (0,), t.random_level(8, 12, f), 8, 12, f, rect=struct.pack('<4i', 16, 0, 24, 12), flags=0x8000)     # NO_DIRTY_UPDATE
            x.AddDirtyRect(struct.pack('<4i', 16, 0, 24, 12))
            t.quad(W=32, H=32)
            yield 'AddDirtyRect %s' % fname(f), t.grab()
    x = t.tex(32, 32, 21, 0)
    s = t.own(x.GetSurfaceLevel(1, OUT('Surface')))
    t.put_level(s, (), t.random_level(16, 16, 21), 16, 16, 21)
    d.SetTexture(0, x); t.ss(0, 7, 1, 9, 1)
    t.rt(16, 16); t.quad(W=16, H=16)
    yield 'lock through the surface', t.grab()
    yield 'description', s.GetDesc(OUT(32))


@scene
def filters(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    d.SetTexture(0, t.tex(32, 32, 21, 0))
    t.rt()
    for mip in 0, 1, 2:
        for f in 1, 2:
            t.ss(0, 5, f, 6, f, 7, mip)
            for u in .5, 1.7, 3., 6.3:
                t.quad(uv=(0, 0, u, u))
                yield 'mip %d filter %d scale %g~4' % (mip, f, u), t.grab()
    t.ss(0, 5, 2, 6, 2, 7, 2)
    for b in -1., .5, 1.3, 9.:
        t.ss(0, 8, b); t.quad(uv=(0, 0, 2, 2))
        yield 'bias %g~4' % b, t.grab()
    t.ss(0, 8, 0.)
    for m in 1, 3, 9:
        t.ss(0, 9, m); t.quad()
        yield 'largest level %d~4' % m, t.grab()
    t.ss(0, 9, 2, 7, 0); t.quad()
    yield 'largest level 2 without mips~4', t.grab()
    t.ss(0, 9, 0)
    v = t.verts([(-1, 1, .5, 1, 0, 0, 0, 0, 1), (1, 1, .5, 1, 0, 8, 0, 0, 1), (-9, -9, 4.5, 9, 0, 0, 80, 0, 1), (9, -9, 4.5, 9, 0, 72, 80, 0, 1)])
    for f, a in (2, 1), (3, 1), (3, 4), (3, 16):
        t.ss(0, 6, f, 10, a, 7, 2); d.DrawPrimitiveUP(5, 2, v, STRIDE)
        yield 'slanted, filter %d anisotropy %d~4' % (f, a), t.grab()
    m = t.make('CreateTexture', 32, 32, 3, 0, 21, 1)
    for i in range(3):
        t.put_level(m, (i,), t.random_level(32 >> i, 32 >> i, 21), 32 >> i, 32 >> i, 21)
    d.SetTexture(0, m); t.ss(0, 6, 2, 7, 2, 10, 1); t.quad(uv=(0, 0, 12, 12))
    yield 'three levels only~4', t.grab()
    m.SetLOD(1); t.quad()
    yield 'SetLOD~4', t.grab()
    yield 'GetLOD', m.GetLOD()


@scene
def addressing(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1); t.rt()
    for w, h in (16, 16), (11, 6):
        d.SetTexture(0, t.tex(w, h))
        for u in range(1, 6):
            for v in {u, 3}:
                for f in 1, 2:
                    t.ss(0, 1, u, 2, v, 4, 0x80ff4020, 5, f, 6, f)
                    t.quad(uv=(-1.63, -1.41, 2.33, 2.57))
                    yield '%dx%d modes %d %d filter %d~4' % (w, h, u, v, f), t.grab()
    for f in 28, 50, 51, 23, 114, fourcc('DXT1'):   # the border passes through the same component rules as texels
        d.SetTexture(0, t.tex(16, 16, f)); t.ss(0, 1, 4, 2, 4, 5, 1, 6, 1); t.quad(uv=(-1, -1, 2, 2))
        yield 'border of format %s~9' % fname(f), t.grab()


@scene
def cube_volume(t):
    d = t.d
    t.vs(); t.rs(7, 0, 22, 1); t.rt()
    c = t.make('CreateCubeTexture', 16, 0, 0, 21, 1)
    for f in range(6):
        for i in range(5):
            t.put_level(c, (f, i), t.random_level(16 >> i, 16 >> i, 21), 16 >> i, 16 >> i, 21)
    d.SetTexture(0, c)
    for f in 1, 2:
        t.ss(0, 5, f, 6, f, 7, f, 1, 3, 2, 3, 3, 3)
        for k, e in enumerate(('float3(1, t.y, t.x)', 'float3(-1, t.y, t.x)', 'float3(t.x, 1, t.y)', 'float3(t.x, -1, t.y)', 'float3(t.xy, 1)', 'float3(t.xy, -1)')):
            t.ps('samplerCUBE s : register(s0); float4 main(float4 t : TEXCOORD0) : COLOR { return texCUBE(s, %s); }' % e)
            t.quad(uv=(-1, -1, 1, 1))
            got = t.grab()                          # the seams depend on the driver
            yield 'cube face %d filter %d~4' % (k, f), got if f == 1 else got[4:-4, 4:-4]
    t.ps('samplerCUBE s : register(s0); float4 main(float4 t : TEXCOORD0) : COLOR { return texCUBE(s, float3(t.xy * 1.5, .9)); }')
    for a in 1, 2, 3, 4, 5:
        t.ss(0, 7, 0, 1, a, 2, a, 3, a)
        t.quad(uv=(-1, -1, 1, 1))
        yield 'across cube faces, address mode %d~4' % a, t.grab()
    v = t.make('CreateVolumeTexture', 8, 8, 4, 0, 0, 21, 1)

    def put(level, box, data, w, h):
        raw = v.LockBox(level, OUT(16), box, 0)
        row, sl = struct.unpack('<2i', raw[:8])
        p = int.from_bytes(raw[8:8 + t.api.P], 'little')
        for k in range(len(data) // (4 * w)):
            t.api.write(p + k // h * sl + k % h * row, data[4 * w * k:4 * w * (k + 1)])
        v.UnlockBox(level)
    for i in range(4):
        w = max(1, 8 >> i)
        put(i, None, t.random_level(w, w * max(1, 4 >> i), 21), w, w)
    d.SetTexture(0, v)
    t.ps('sampler3D s : register(s0); float4 main(float4 t : TEXCOORD0) : COLOR { return tex3D(s, float3(t.xy, t.x * .7 + t.y * .3)); }')
    for f in 1, 2:
        for a in 1, 3, 4:
            t.ss(0, 5, f, 6, f, 7, f, 1, a, 2, a, 3, a, 4, 0xff00ff00)
            t.quad(uv=(-.4, -.4, 1.6, 1.6))
            yield 'volume filter %d address %d~4' % (f, a), t.grab()
    put(0, struct.pack('<6I', 2, 2, 6, 6, 1, 3), bytes([0, 0, 255, 255]) * 32, 4, 4)
    t.quad()
    yield 'volume box~4', t.grab()
    yield 'descriptions', (v.GetLevelDesc(1, OUT(28)), c.GetLevelDesc(2, OUT(32)), v.GetLevelCount(), c.GetLevelCount(), c.GetType(), v.GetType())


@scene
def render_to_texture(t):
    d = t.d
    t.vs(); t.ps(); t.rs(7, 0, 22, 1)
    for f in 21, 113, 114:
        x = t.make('CreateTexture', 32, 32, 1, 1, f, 0)
        d.SetRenderTarget(0, t.own(x.GetSurfaceLevel(0, OUT('Surface'))))
        d.Clear(0, None, 1, 0xff203040, 1.0, 0)
        t.ps(); t.quad(4, 6, 30, 20, W=32, H=32, color=[0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff])
        t.rt()
        t.ps(PS_TEX); d.SetTexture(0, x); t.quad()
        yield 'format %d' % f, t.grab()
        d.SetTexture(0, None)
    c = t.make('CreateCubeTexture', 16, 1, 1, 21, 0)
    t.ps()
    for k in range(6):
        d.SetRenderTarget(0, t.own(c.GetCubeMapSurface(k, 0, OUT('Surface'))))
        d.Clear(0, None, 1, 0xff000000 | 0x203040 * (k + 1) & 0xffffff, 1.0, 0)
        t.quad(0, 0, 5 + k, 5, W=16, H=16)
    t.rt(); d.SetTexture(0, c)
    for k, e in enumerate(('float3(1, t.y, t.x)', 'float3(-1, t.y, t.x)', 'float3(t.x, 1, t.y)', 'float3(t.x, -1, t.y)', 'float3(t.xy, 1)', 'float3(t.xy, -1)')):
        t.ps('samplerCUBE s : register(s0); float4 main(float4 t : TEXCOORD0) : COLOR { return texCUBE(s, %s); }' % e)
        t.quad(uv=(-1, -1, 1, 1))
        yield 'cube face %d' % k, t.grab()
    d.SetTexture(0, None)
    x = t.make('CreateTexture', 32, 32, 0, 0x401, 21, 0)           # AUTOGENMIPMAP
    d.SetRenderTarget(0, t.own(x.GetSurfaceLevel(0, OUT('Surface'))))
    t.ps(PS_UV); t.quad(W=32, H=32)
    t.rt(); t.ps(PS_TEX); d.SetTexture(0, x); t.ss(0, 5, 2, 6, 2, 7, 2); t.quad(uv=(0, 0, 6, 6))
    yield 'generated levels~6', t.grab()
    d.SetTexture(0, None)
    x = t.make('CreateTexture', 32, 32, 3, 1, 21, 0)
    t.ps()
    for i in range(3):
        d.SetRenderTarget(0, t.own(x.GetSurfaceLevel(i, OUT('Surface'))))
        d.Clear(0, None, 1, 0xff << 8 * i | 0xff000000, 1.0, 0)
        t.quad(1, 2, 3, 4, W=32 >> i, H=32 >> i)
    t.rt(); t.ps(PS_TEX); d.SetTexture(0, x); t.ss(0, 5, 1, 6, 1, 7, 1)
    for i in range(3):
        t.ss(0, 9, i); t.quad(0, 21 * i, 64, 21 * i + 21)
    yield 'into levels', t.grab()


@scene
def several_targets(t):
    d = t.d
    t.vs(); t.rs(7, 0, 22, 1)
    targets = [t.rt(slot=k) for k in range(4)]
    d.Clear(0, None, 1, 0xff102030, 1.0, 0)
    t.ps('struct O { float4 a : COLOR0; float4 b : COLOR1; float4 c : COLOR2; float4 d : COLOR3; }; O main(float4 t : TEXCOORD0) { O o; o.a = t; o.b = t.yxyx; o.c = 1 - t; o.d = t * t; return o; }')
    t.quad(5, 5, 60, 50)
    t.rs(190, 1, 191, 2, 192, 4)
    t.quad(20, 10, 40, 64, uv=(1, 1, 0, 0))
    for k, s in enumerate(targets):
        yield 'target %d' % k, t.grab(s)
    t.rs(27, 1, 19, 2, 20, 2, 190, 15, 191, 15, 192, 15)
    t.quad(0, 0, 30, 30, uv=(0, 0, .3, .3))
    for k, s in enumerate(targets):
        yield 'blended target %d' % k, t.grab(s)
    t.rs(27, 0)
    d.SetRenderTarget(2, None)
    t.quad(0, 40, 64, 64)
    yield 'one removed', np.concatenate([t.grab(s) for s in targets])
    d.SetRenderTarget(1, None); d.SetRenderTarget(3, None)
    t.ps(PS_UV)
    t.quad(0, 0, 9, 9)
    yield 'only the first', np.concatenate([t.grab(s) for s in targets])


@scene
def copies(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1)
    sysm = t.make('CreateOffscreenPlainSurface', 32, 32, 21, 2)
    t.put_level(sysm, (), t.random_level(32, 32, 21), 32, 32, 21)
    a = t.rt(32, 32); b = t.rt(64, 48)
    d.UpdateSurface(sysm, None, a, None)
    yield 'UpdateSurface', t.grab(a)
    d.UpdateSurface(sysm, struct.pack('<4i', 3, 5, 20, 25), a, struct.pack('<2i', 10, 2))
    yield 'UpdateSurface part', t.grab(a)
    for f in 1, 2:                                  # enlarging is not compared: this driver stretches by (source - 1) / target
        d.StretchRect(a, None, b, struct.pack('<4i', 5, 6, 37, 38), f)
        yield 'StretchRect same size, filter %d' % f, t.grab(b)
        d.StretchRect(a, struct.pack('<4i', 2, 3, 30, 20), b, struct.pack('<4i', 10, 11, 20, 20), f)
        yield 'StretchRect smaller, filter %d~4' % f, t.grab(b)
        d.StretchRect(b, None, a, None, f)
        yield 'StretchRect smaller, all, filter %d~4' % f, t.grab(a)
    h = t.rt(32, 32, 113)
    d.StretchRect(a, None, h, None, 0)
    yield 'StretchRect to float~4', t.grab(h)
    d.StretchRect(h, None, a, struct.pack('<4i', 0, 0, 16, 16), 1)
    yield 'StretchRect from float~4', t.grab(a)
    d.ColorFill(a, struct.pack('<4i', 3, 4, 20, 9), 0x12345678)
    yield 'ColorFill~4', t.grab(a)
    d.ColorFill(h, None, 0x80ff4020)
    yield 'ColorFill float', t.grab(h)
    p = t.make('CreateOffscreenPlainSurface', 32, 32, 21, 0)
    d.ColorFill(p, None, 0xff00ff80)
    d.UpdateSurface(sysm, struct.pack('<4i', 0, 0, 9, 9), p, struct.pack('<2i', 1, 1))
    d.StretchRect(p, None, a, None, 0)
    yield 'default pool surface', t.grab(a)
    t.rt()
    for f in 21, fourcc('DXT1'), 50:
        x, y = t.tex(32, 16, f, 0, 0, 2), t.make('CreateTexture', 32, 16, 0, 0, f, 0)
        d.UpdateTexture(x, y)
        d.SetTexture(0, y); t.ss(0, 5, 1, 6, 1, 7, 1)
        for i in range(3):
            t.ss(0, 9, i); t.quad(0, i * 20, 64, i * 20 + 20)
        yield 'UpdateTexture %s' % fname(f), t.grab()
        t.put_level(x, (0,), t.random_level(8, 8, f), 8, 8, f, rect=struct.pack('<4i', 8, 4, 16, 12))
        d.UpdateTexture(x, y)
        t.ss(0, 9, 0); t.quad(0, 0, 64, 20)
        yield 'UpdateTexture part %s' % fname(f), t.grab()
        q = t.own(y.GetSurfaceLevel(1, OUT('Surface')))
        m = t.own(t.tex(16, 8, f, 1, 0, 2).GetSurfaceLevel(0, OUT('Surface')))
        t.put_level(m, (), t.random_level(16, 8, f), 16, 8, f)
        d.UpdateSurface(m, struct.pack('<4i', 4, 0, 12, 4), q, struct.pack('<2i', 8, 4))
        t.ss(0, 9, 1); t.quad(0, 20, 64, 40)
        yield 'UpdateSurface to a level %s' % fname(f), t.grab()
        t.ss(0, 9, 0)
    y = t.make('CreateTexture', 16, 8, 0, 0, 21, 0)
    d.UpdateTexture(t.tex(32, 16, 21, 0, 0, 2), y)
    d.SetTexture(0, y); t.quad()
    yield 'UpdateTexture to a smaller one', t.grab()
    x = t.make('CreateTexture', 32, 32, 1, 1, 21, 0)
    s = t.own(x.GetSurfaceLevel(0, OUT('Surface')))
    d.StretchRect(b, None, s, None, 2); d.SetTexture(0, x); t.quad()
    yield 'StretchRect to a texture~4', t.grab()
    d.SetDepthStencilSurface(None)
    z, z2 = t.depth(), t.make('CreateDepthStencilSurface', 64, 64, 75, 0, 0, 0)
    t.ps(); t.rs(7, 1); t.quad(0, 0, 30, 30, z=.3)
    d.SetDepthStencilSurface(None)
    d.EndScene(); d.StretchRect(z, None, z2, None, 0); d.BeginScene()
    d.SetDepthStencilSurface(z2)
    t.rt(); t.quad(z=.4, color=0xffff0000)
    yield 'StretchRect of depth', t.grab()


@scene
def between_frames(t):
    """State that stays set over a Present, objects that come back at the name of a deleted one, and draws mixed with clears and copies."""
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(22, 1, 27, 1, 19, 5, 20, 6, 174, 1)
    s = t.rt(); t.depth(); d.SetScissorRect(struct.pack('<4i', 3, 3, 60, 50))
    vb = t.buffer(t.verts([(a, b, .5, 1, 0xffffff00, a, b, 0, 1) for a, b in ((-1, 1), (1, 1), (-1, -1), (1, -1))]))
    ib = t.buffer(struct.pack('<6H', 0, 1, 2, 2, 1, 3), 101)
    d.SetStreamSource(0, vb, 0, STRIDE); d.SetIndices(ib); d.SetTexture(0, t.tex(16, 16))
    for k in range(6):
        d.DrawIndexedPrimitive(4, 0, 0, 4, 0, 2)
        yield 'before %d' % k, t.grab(s)
        d.EndScene(); d.Present(None, None, 0, None); d.BeginScene()
        d.DrawIndexedPrimitive(4, 0, 0, 4, 0, 2)
        yield 'after %d' % k, t.grab(s)
        x = t.tex(16, 16)
        t.objects.remove(x)
        d.SetTexture(0, x); x.Release()
        if k == 1:
            d.Clear(0, None, 1, 0x40102030, 1., 0)
        if k == 2:
            m = t.make('CreateRenderTarget', 64, 64, 21, 0, 0, 0)
            d.StretchRect(s, None, m, None, 0); d.StretchRect(m, struct.pack('<4i', 0, 0, 20, 20), s, struct.pack('<4i', 40, 40, 60, 60), 0)
        if k == 3:
            t.quad(0, 0, 30, 30)
            d.SetStreamSource(0, vb, 0, STRIDE)
        if k == 4:
            vb = t.buffer(t.verts([(a, b, .5, 1, 0xffffff00, b, a, 0, 1) for a, b in ((-1, .5), (.5, 1), (-1, -1), (1, -1))]))
            d.SetStreamSource(0, vb, 0, STRIDE)
        d.SetIndices(ib)


# ---------------------------------------------------------------- scenes: vertex input
@scene
def vertex_types(t):
    d = t.d
    t.ps(PS_UV)
    t.rs(7, 0, 22, 1); t.rt(16, 16, 116)
    size = [4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8]
    for ty in [k for k in range(17) if k not in (11, 12, 13, 14)]:      # this PC's Direct3D does not offer those four
        raw = t.rng.integers(0, 256, 6 * 16).astype('u1').tobytes()
        if ty < 4 or ty > 14:
            f = t.rng.uniform(-4, 4, 24)
            raw = f.astype('<f4').tobytes() if ty < 4 else f.astype('<f2').tobytes() * 2
        for scale in (1., 1 / 32768) if ty in (5, 6, 7) else (1.,):
            t.vs('struct V { float4 p : POSITION; float4 t : TEXCOORD0; }; V main(float4 p : POSITION, float4 x : NORMAL) { V o; o.p = p; o.t = x * %g; return o; }' % scale)
            t.decl([(0, 0, 1, 0, 0, 0), (1, 4, ty, 0, 3, 0)])
            d.SetStreamSource(0, t.buffer(struct.pack('<8f', -1, 1, 1, 1, -1, -1, 1, -1)), 0, 8)
            d.SetStreamSource(1, t.buffer(bytes(4) + raw + bytes(32)), 0, size[ty] + 4)
            d.DrawPrimitive(5, 0, 2)
            yield 'type %d scale %g' % (ty, scale), t.grab()


@scene
def streams(t):
    d = t.d
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; }; V main(float2 p : POSITION, float3 o : TEXCOORD1, float4 c : COLOR0, float4 e : COLOR1) { V r; r.p = float4(p * o.z + o.xy, 0, 1); r.c = c * .75 + e * .25; return r; }')
    t.ps(); t.rs(7, 0, 22, 1)
    t.decl([(0, 0, 1, 0, 0, 0), (1, 0, 2, 0, 5, 1), (1, 12, 4, 0, 10, 0), (2, 4, 4, 0, 10, 1)])
    corner = t.buffer(struct.pack('<8f', -1, 1, 1, 1, -1, -1, 1, -1))
    inst = b''.join(struct.pack('<3fI', *[float(x) for x in t.rng.uniform(-.8, .8, 2)], .15, int(t.rng.integers(1 << 32))) for _ in range(14))
    extra = t.rng.integers(0, 256, 14 * 8).astype('u1').tobytes()
    d.SetStreamSource(0, corner, 0, 8)
    d.SetStreamSource(1, t.buffer(inst), 16, 16)
    d.SetStreamSource(2, t.buffer(extra), 0, 8)
    d.SetIndices(t.buffer(struct.pack('<6H', 0, 1, 2, 2, 1, 3), 101))
    t.rt()
    d.DrawPrimitive(5, 0, 2)
    yield 'three streams', t.grab()
    for div in 1, 2, 3:
        t.rt()
        d.SetStreamSourceFreq(0, 1 << 30 | 9); d.SetStreamSourceFreq(1, 2 << 30 | 1); d.SetStreamSourceFreq(2, 2 << 30 | div)
        d.DrawIndexedPrimitive(4, 0, 0, 4, 0, 2)
        yield 'instances, divisor %d' % div, t.grab()
    d.SetStreamSourceFreq(0, 1); d.SetStreamSourceFreq(1, 1); d.SetStreamSourceFreq(2, 1)
    t.rt(); d.DrawIndexedPrimitive(4, 0, 0, 4, 0, 2)
    yield 'instances off', t.grab()
    d.SetStreamSource(1, t.buffer(inst), 0, 0)
    t.rt(); d.DrawPrimitive(5, 0, 2)
    yield 'stride 0', t.grab()
    # attributes the declaration does not have
    t.decl([(0, 0, 1, 0, 0, 0)])
    t.vs('struct V { float4 p : POSITION; float4 t : TEXCOORD0; }; V main(float2 p : POSITION, float4 a : COLOR0, float4 b : COLOR1, float4 c : TEXCOORD3, float4 n : NORMAL) { V r; r.p = float4(p, 0, 1); r.t = p.x < 0 ? p.y < 0 ? a : b : p.y < 0 ? c : n; return r; }')
    t.ps(PS_UV); t.rt()
    d.DrawPrimitive(5, 0, 2)
    yield 'missing attributes', t.grab()


@scene
def dynamic_buffers(t):
    d = t.d
    t.vs(); t.ps(); t.rs(7, 0, 22, 1); t.rt()
    vb = t.make('CreateVertexBuffer', 40 * STRIDE, 0x208, 0, 0)
    ib = t.make('CreateIndexBuffer', 200, 0x208, 101, 0)
    d.SetStreamSource(0, vb, 0, STRIDE); d.SetIndices(ib)
    at = 0
    for k in range(14):
        flags = 0x1000 if k else 0x2000
        if at + 4 > 40:
            at, flags = 0, 0x2000
        x, y = [float(q) for q in t.rng.uniform(-1, .5, 2)]
        c = int(t.rng.integers(1 << 32))
        t.fill(vb, t.verts([(x + a / 2, y + b / 2, .5, 1, c, 0, 0, 0, 1) for a, b in ((0, 1), (1, 1), (0, 0), (1, 0))]), at * STRIDE, flags)
        t.fill(ib, struct.pack('<6H', at, at + 1, at + 2, at + 2, at + 1, at + 3), 12 * k, 0x1000 if k else 0x2000)
        d.DrawIndexedPrimitive(4, 0, at, 4, 6 * k, 2)
        at += 4
    yield 'streaming', t.grab()
    t.rt()
    for k in range(4):                              # the game locks half of the bytes it writes; only the port has to cope
        t.fill(ib, struct.pack('<6H', 0, 1, 2, 2, 1, 3), 12 * k, 0x1000 if k else 0x2000, n=6 if t.api.name == 'port' else 12)
        t.fill(vb, t.verts([(-1 + k / 2 + a / 3, b / 2, .5, 1, 0xff00ff80, 0, 0, 0, 1) for a, b in ((0, 1), (1, 1), (0, 0), (1, 0))]), 4 * k * STRIDE, 0x1000)
        d.DrawIndexedPrimitive(4, 4 * k, 0, 4, 6 * k, 2)
    yield 'index lock with too small a size', t.grab()
    m = t.buffer(bytes(8 * STRIDE))                 # a part, then all of a static buffer, between draws
    d.SetStreamSource(0, m, 0, STRIDE)
    box = lambda x, y, c: t.verts([(x + a, y + b, .5, 1, c, 0, 0, 0, 1) for a, b in ((0, 1), (1, 1), (0, 0), (1, 0))])
    t.fill(m, box(-1, -1, 0xffffff00), 4 * STRIDE); d.DrawPrimitive(5, 4, 2)
    t.fill(m, box(0, 0, 0xffff00ff), 4 * STRIDE); d.DrawPrimitive(5, 4, 2)
    t.fill(m, box(0, -1, 0xff00ffff) + box(-.5, -.5, 0xffffffff), 0, n=0); d.DrawPrimitive(5, 0, 2); d.DrawPrimitive(5, 4, 2)
    yield 'static buffer changed between draws', t.grab()
    yield 'descriptions', (vb.GetDesc(OUT(24)), ib.GetDesc(OUT(20)))


@scene
def fvf(t):
    d = t.d
    t.ps('float4 main(float4 a : TEXCOORD0, float4 b : TEXCOORD1) : COLOR { return a + b; }'); t.rs(7, 0, 22, 1); t.rt(16, 16, 116)
    src = 'struct V { float4 p : POSITION; float4 a : TEXCOORD0; float4 b : TEXCOORD1; }; V main(float4 p : POSITION%s) { V o; o.p = float4(p.xyz, 1); o.a = %s; o.b = %s; return o; }'
    pos = [(-1, 1, 0), (1, 1, 0), (-1, -1, 0), (1, -1, 0)]
    f = lambda n: struct.pack('<%df' % n, *[float(x) for x in t.rng.uniform(0, 1, n)])
    u = lambda n: t.rng.integers(0, 256, 4 * n).astype('u1').tobytes()
    for code, inp, a, b, tail in (
            (0x002 | 0x40, ', float4 c : COLOR0', 'c', '0', lambda: u(1)),
            (0x002 | 0x10 | 0x40 | 0x80 | 0x100, ', float3 n : NORMAL, float4 c : COLOR0, float4 s : COLOR1, float4 u : TEXCOORD0', 'c * n.xyzx', 's * .5 + u * .3', lambda: f(3) + u(2) + f(2)),
            (0x002 | 0x300 | 1 << 16 | 3 << 18 | 2 << 20, ', float4 u : TEXCOORD0, float4 v : TEXCOORD1, float4 w : TEXCOORD2', 'u * .5', 'v * .3 + w * .4', lambda: f(8)),
            (0x006 | 0x40, ', float4 w : BLENDWEIGHT, float4 c : COLOR0', 'c', 'w', lambda: f(1) + u(1)),
            (0x00a | 0x1000 | 0x40, ', float4 w : BLENDWEIGHT, float4 i : BLENDINDICES, float4 c : COLOR0', 'c * w', 'i / 255', lambda: f(2) + u(2)),
            (0x002 | 0x20 | 0x40, ', float q : PSIZE, float4 c : COLOR0', 'c * q', '0', lambda: f(1) + u(1))):
        d.SetFVF(code)
        t.vs(src % (inp, a, b))
        data = [struct.pack('<3f', *p) + tail() for p in pos]
        d.DrawPrimitiveUP(5, 2, b''.join(data), len(data[0]))
        yield 'code %x' % code, t.grab()
        yield 'get %x' % code, d.GetFVF(OUT(4))
    t.decl(DECL)
    yield 'after a declaration', d.GetFVF(OUT(4))


# ---------------------------------------------------------------- scenes: shaders
FOUR = [0xff804020, 0x80ffffff, 0x4000ff80, 0x10c0a0ff]


def stripes(t):                                     # 16 vertices with different inputs. No vertex shader here uses lit: this PC's driver crashes on it
    for q in range(4):
        t.quad(8 * q, 0, 8 * q + 8, 32, W=32, H=32, uv=(q / 4 or .02, q / 5, q / 4 + .2, 1), color=FOUR[q:] + FOUR[:q], s=.3, q=.8)


@scene
def pixel_instructions(t):
    t.rs(7, 0, 22, 1); t.rt(32, 32, 116)
    t.pc(0, .3, -.7, 1.5, 2., -1., .25, .5, 4.)
    for e in ('c * k0 + k1', 'saturate(t * 3 - 1)', 'float4(dot(t, k0), dot(t.xyz, k1.xyz), dot(t.xy, k0.xy), 1)', 'min(t, k0) + max(t, k1)', 't < .5 ? k0 : k1',
              'float4(1 / (t.x + .1), rsqrt(t.y + .1), sqrt(t.x), 1)', 'float4(exp2(t.x), log2(t.y + .01), pow(t.x, 2.3), pow(t.y, k0.w))', 'float4(sin(t.x * 6), cos(t.y * 6), 0, 1)',
              'float4(normalize(t.xyz + .1), 1)', 'lerp(k0, k1, t)', 'frac(t * 5 - 2)', 'floor(t * 5 - 2)', 'abs(t - .5) * 4', 'float4(cross(t.xyz, k0.xyz), 1)', 'sign(t - .5)',
              'lit(t.x - .3, t.y - .3, 5)', 'step(t, k0)', 't.wzyx * -k0.yxwz', 'float4(length(t.xyz), distance(t.xyz, k0.xyz), 0, 1)', 'float4(fmod(t.x * 5, 1.5), atan2(t.y, t.x + .1), asin(t.x), 1)',
              'reflect(t, k0)', 'c * c.a'):
        src = 'float4 k0 : register(c0); float4 k1 : register(c1); float4 main(float4 c : COLOR0, float4 t : TEXCOORD0) : COLOR { return %s; }' % e
        for m in 'ps_2_0', 'ps_2_b', 'ps_3_0':
            t.vs(target='vs_3_0' if m == 'ps_3_0' else 'vs_2_0')
            t.ps(src, m)
            t.quad(W=32, H=32, color=FOUR, s=.3, q=.8)
            yield '%s %s' % (m, e), t.grab()


@scene
def pixel_flow(t):
    d = t.d
    t.rs(7, 0, 22, 1)
    d.SetTexture(0, t.tex(16, 16, 21, 0)); t.ss(0, 5, 2, 6, 2, 7, 2)
    d.SetTexture(2, t.tex(8, 8)); t.ss(2, 5, 1, 6, 1)
    t.pc(0, *[float(v) for v in t.rng.uniform(-1, 1, 64)])
    d.SetPixelShaderConstantI(0, struct.pack('<8i', 5, 0, 1, 0, 3, 2, 2, 0), 2)
    d.SetPixelShaderConstantB(0, struct.pack('<4i', 1, 0, 1, 0), 4)
    head = 'float4 k[16] : register(c0); int4 n : register(i0); int4 m : register(i1); bool b0 : register(b0); bool b1 : register(b1); sampler2D s : register(s0); sampler2D z : register(s2);'
    for name, target, body in (
            ('texkill', 'ps_2_0', 'clip(t.x - .3); clip(.8 - t.y); return c;'),
            ('texkill xy', 'ps_3_0', 'clip(t.xy - .3); return c;'),
            ('derivatives', 'ps_2_a', 'return float4(ddx(t.x * t.y) * 20, ddy(t.x * t.y) * 20, fwidth(t.x) * 20, 1);'),
            ('derivatives 3', 'ps_3_0', 'return float4(ddx(t.x * t.y) * 20, ddy(t.x * t.y) * 20, ddy(t.y) * 20, 1);'),
            ('if 3', 'ps_3_0', '[branch] if (t.x > .5) { [branch] if (t.y > .5) return k[1]; return tex2Dlod(s, float4(t.xy, 0, 2)); } return k[2] * c;'),
            ('if bool', 'ps_3_0', 'float4 r = c; [branch] if (b0) r = r * t; [branch] if (b1) r = 0; return r;'),
            ('loop', 'ps_3_0', 'float4 r = 0; [loop] for (int i = 0; i < n.x; i++) r = r * .7 + abs(sin(t * (i + 1))); return r;'),
            ('loop with break', 'ps_3_0', 'float4 r = c; [loop] for (int i = 0; i < 20; i++) { r = r * .9; if (r.x + t.x < .5) break; } return r;'),
            ('nested loops', 'ps_3_0', 'float4 r = 0; [loop] for (int i = 0; i < n.x; i++) { [loop] for (int j = 0; j < m.x; j++) r += t * .05 * (j + 1); r *= .95; } return r;'),
            ('predicate', 'ps_2_a', '[predicate] if (t.x > .5) c = t; [predicate] if (t.y < c.y) c = c.wzyx; return c;'),
            ('texldp', 'ps_2_0', 'return tex2Dproj(s, float4(t.xy, 0, t.x + .5));'),
            ('texldb', 'ps_2_0', 'return tex2Dbias(s, float4(t.xy, 0, t.x * 3));'),
            ('texldl', 'ps_3_0', 'return tex2Dlod(s, float4(t.xy, 0, t.x * 5));'),
            ('texldd', 'ps_2_a', 'return tex2Dgrad(s, t.xy, t.xy * .2, t.yx * .1);'),
            ('dependent read', 'ps_2_0', 'float4 a = tex2D(z, t.xy); return tex2D(s, a.xy * .1 + t.yx) * a.w;'),
            ('swizzled read', 'ps_2_b', 'return tex2D(s, t.yx).zwxy + tex2D(z, t.xx).wwww * .2;')):
        t.vs(target='vs_3_0' if '3_' in target else 'vs_2_0')
        t.ps(head + 'float4 main(float4 c : COLOR0, float4 t : TEXCOORD0) : COLOR { %s }' % body, target)
        t.rt(32, 32, 116, clear=0xff202020)
        t.quad(W=32, H=32, color=FOUR, s=.3, q=.8)
        yield name + '~8', t.grab()
    t.vs(target='vs_3_0')
    t.ps('float4 main(float4 c : COLOR0, float f : VFACE) : COLOR { return f > 0 ? c : float4(0, abs(f), .5, 1); }', 'ps_3_0')
    t.rt()
    d.DrawPrimitiveUP(4, 8, t.verts(random_tris(t, 8, .9)), STRIDE)
    yield 'vFace', t.grab()
    t.rt(); t.depth(); t.rs(7, 1); t.vs()
    t.ps('float4 main(float4 c : COLOR0, float4 t : TEXCOORD0, out float z : DEPTH) : COLOR { z = t.x; return c; }')
    t.quad(z=.1, color=0xffff0000)
    t.ps(); t.quad(z=.4, color=0xff00ff00)
    yield 'oDepth', t.grab()
    t.rs(7, 0)
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; float4 d : COLOR1; float4 t : TEXCOORD0; float2 u : TEXCOORD3; float3 n : NORMAL; float w : TEXCOORD7; float4 g : TANGENT; float4 b : BINORMAL; float4 x : TEXCOORD8; };'
         ' V main(float4 p : POSITION, float4 c : COLOR0, float4 t : TEXCOORD0) { V o; o.p = p; o.c = c * 3; o.d = c.wzyx - .5; o.t = t; o.u = t.yx; o.n = t.xyx; o.w = t.x * t.y; o.g = t * 3; o.b = t.wzyx * c; o.x = c.yxzw; return o; }', 'vs_3_0')
    t.ps('float4 main(float4 c : COLOR0, float4 d : COLOR1, float2 u : TEXCOORD3, float3 n : NORMAL, float w : TEXCOORD7, float4 g : TANGENT, float4 b : BINORMAL, float4 x : TEXCOORD8) : COLOR { return c * .3 + d * .2 + float4(u, w, 1) * .2 + n.xyzz * .1 + g * .3 + b * .7 + x; }', 'ps_3_0')
    t.rt(32, 32, 116); t.quad(W=32, H=32, color=FOUR)
    yield 'model 3 varyings', t.grab()
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; float4 d : COLOR1; }; V main(float4 p : POSITION, float4 c : COLOR0) { V o; o.p = p; o.c = c * 3 - .5; o.d = c.wzyx - .5; return o; }')
    t.ps('float4 main(float4 c : COLOR0, float4 d : COLOR1, float4 e : TEXCOORD5) : COLOR { return c * .3 + d * .2 + e.xyzz; }')
    t.rt(32, 32, 116); t.quad(W=32, H=32, color=FOUR)
    yield 'model 2 colours are clamped', t.grab()


@scene
def vertex_instructions(t):
    d = t.d
    t.rs(7, 0, 22, 1); t.rt(32, 32, 116)
    t.vc(0, *[float(x) for x in t.rng.uniform(-1, 1, 256)])
    t.vc(200, *[float(x) for x in t.rng.uniform(-1, 1, 64)])
    d.SetVertexShaderConstantI(0, struct.pack('<8i', 4, 1, 2, 0, 3, 0, 1, 0), 2)
    d.SetVertexShaderConstantB(0, struct.pack('<4i', 1, 0, 1, 0), 4)
    head = 'float4 k[64] : register(c0); float4 h[16] : register(c200); int4 n : register(i0); int4 m : register(i1); bool b0 : register(b0); bool b1 : register(b1); struct V { float4 p : POSITION; float4 t : TEXCOORD0; };'
    for e in ('mul(t, float4x4(k[0], k[1], k[2], k[3]))', 'mul(float4x4(k[0], k[1], k[2], k[3]), t)', 'float4(mul(t.xyz, (float3x3)float4x4(k[4], k[5], k[6], k[7])), 1)',
              'k[(int)(t.x * 9)]', 'k[(int)(t.x * 5) * 3 + 2] + k[(int)(t.y * 5) + 7]', 'h[(int)(t.x * 9 + t.y * 5)]', 'k[c.x * 50]', 'float4(sin(t.x * 7), cos(t.y * 7), exp(t.x), log(t.y + .1))',
              'float4(normalize(t.xyz + .1), dot(t, c))', 't.x < t.y ? c : t', 'float4(pow(t.x + .1, 2.5), 1 / (t.y + .1), rsqrt(t.x + .1), 1)', 'frac(t * 7 - 3)', 'c.wzyx',
              'sign(t - .5) + abs(t - .4) + floor(t * 3)'):
        for m in 'vs_2_0', 'vs_3_0':
            t.ps(PS_UV, m.replace('v', 'p'))
            t.vs(head + 'V main(float4 p : POSITION, float4 c : COLOR0, float4 t : TEXCOORD0) { V o; o.p = p; o.t = %s; return o; }' % e, m)
            stripes(t)
            yield '%s %s' % (m, e), t.grab()
    for name, m, body in (('loop', 'vs_2_0', 'float4 r = 0; for (int i = 0; i < n.x; i++) r += k[i] * t; return r;'), ('loop 3', 'vs_3_0', 'float4 r = 0; [loop] for (int i = 0; i < 12; i++) { r = r * .8 + k[i * 2] * t; if (r.x > .3) break; } return r;'),
                          ('nested', 'vs_3_0', 'float4 r = 0; [loop] for (int i = 0; i < n.x; i++) [loop] for (int j = 0; j < m.x; j++) r += k[i * 3 + j] * t.x; return r;'),
                          ('static if', 'vs_2_0', 'float4 r = t; if (b0) r += k[3]; if (b1) r = 0; else r *= .5; return r;'), ('dynamic if', 'vs_3_0', '[branch] if (t.x > .3) { return k[5]; } else { return k[6] * t; }')):
        t.vs(head + 'float4 f(float4 c, float4 t) { %s } V main(float4 p : POSITION, float4 c : COLOR0, float4 t : TEXCOORD0) { V o; o.p = p; o.t = f(c, t); return o; }' % body, m)
        t.ps(PS_UV, m.replace('v', 'p'))
        stripes(t)
        yield name, t.grab()
    for f in 116, 114, 21, 113:
        d.SetTexture(257, t.tex(8, 8, f, 0)); t.ss(257, 5, 1, 6, 1, 7, 1)
        t.vs('sampler2D s : register(s0); struct V { float4 p : POSITION; float4 t : TEXCOORD0; }; V main(float4 p : POSITION, float4 t : TEXCOORD0) { V o; o.p = p; o.t = tex2Dlod(s, float4(t.xy, 0, t.z)); return o; }', 'vs_3_0')
        t.ps(PS_UV, 'ps_3_0')
        for q in range(4):
            t.quad(8 * q, 0, 8 * q + 8, 32, W=32, H=32, uv=(q / 4 + .07, q / 5 + .07, q / 4 + .2, .93), s=float(q % 3), q=.8)
        yield 'texture fetch, format %d' % f, t.grab()


@scene
def assembled_vertex(t):
    """Instructions the compiler does not emit."""
    d = t.d
    t.rs(7, 0, 22, 1); t.rt(32, 32, 116)
    d.SetVertexShaderConstantI(0, struct.pack('<8i', 4, 1, 2, 0, 3, 5, 1, 0), 2)
    d.SetVertexShaderConstantB(0, struct.pack('<4i', 1, 0, 1, 0), 4)
    t.vc(0, *[float(x) for x in t.rng.uniform(-1, 1, 160)])
    t.vc(0, .3, .7, .5, 1.)
    t.ps(PS_UV)
    io, end = 'dcl_position v0; dcl_color v1; dcl_texcoord v2; ', '; mov oPos, v0; mov oT0, r0'
    for code in ('m4x4 r0, v2, c4', 'm4x3 r0.xyz, v2, c4; mov r0.w, c0.x', 'm3x4 r0, v2, c4', 'm3x3 r0.xyz, v2, c4; mov r0.w, c0.x', 'm3x2 r0.xy, v2, c4; mov r0.zw, c0', 'mov r1, v1; dst r0, r1, v2',
                 'exp r0, v2.x', 'log r0, v2.x', 'expp r0, v2.x', 'logp r0, v2.x', 'rcp r0, v2.x', 'rsq r0, v2.x', 'slt r0, v2, c0.x', 'sge r0, v2, c0.x', 'frc r0, v2', 'mov r1, c2.wzyx; mad r0, v1, -c1, r1', 'mov r1, v1; sub r0, r1, v2',
                 'nrm r0, v2', 'pow r0, v2.x, c0.w', 'crs r0.xyz, v1, c3; mov r0.w, c0.x', 'mov r1, c0; mov r2, c0; mov r3, v2; sgn r0, r3, r1, r2', 'abs r0, -v2', 'mov r1, c2; lrp r0, v2, c1, r1',
                 'mova a0, v2; mov r0, c10[a0.x]', 'mul r1, v1, c0.w; add r1, r1, r1; mova a0, r1; mov r0, c10[a0.w]', 'mul r1.x, v2.x, c0.w; mova a0.y, r1.x; mov r0, c10[a0.y]', 'max r0, v2, c0; min r0, r0, c1',
                 'mov r0, c0; loop aL, i0; add r0, r0, c4[aL]; endloop', 'mov r0, v2; rep i0; mul r0, r0, c0.x; endrep', 'mov r0, v2; if b0; mov r0, c3; else; mov r0, c4; endif',
                 'mov r0, v2; if !b0; mov r0, c3; endif', 
                 'mov r0, v2; callnz l0, b0; callnz l1, b1; call l1; mov oPos, v0; mov oT0, r0; ret; label l0; add r0, r0, c5; ret; label l1; mul r0, r0, c6; ret',
                 'mov r0, v2; loop aL, i0; call l2; endloop; mov oPos, v0; mov oT0, r0; ret; label l2; add r0, r0, c4[aL]; ret'):
        t.vs('vs_2_0; ' + io + code + ('' if 'label' in code else end))
        stripes(t)
        yield 'vs_2_0 ' + code[:70], t.grab()
    for head, code in (('vs_2_x', 'setp_gt p0, v2, c0.x; mov r0, c3; (p0) mov r0, v2; (!p0.x) add r0.y, r0, c4'), ('vs_2_x', 'setp_le p0, v2, c0.x; mov r0, c3; if p0.y; mov r0, v2; endif'),
                       ('vs_2_x', 'mov r0, v2; mov r1, c0; loop aL, i0; add r0, r0, c4[aL]; loop aL, i1; mad r0, r0, r1.x, c4[aL]; endloop; endloop'),
                       ('vs_2_x', 'mov r0, v2; rep i0; add r0, r0, c4; break_gt r0.x, c0.y; endrep'), ('vs_2_x', 'mov r0, v2; rep i0; add r0, r0, c4; setp_gt p0, r0, c0.y; breakp p0.x; endrep'),
                       ('vs_1_1', 'mov a0.x, v2.x; mov r0, c[a0.x + 10]'), ('vs_1_1', 'mov a0.x, -v2.x; mov r0, c[a0.x + 10]'), ('vs_1_1', 'expp r0, v2.x'), ('vs_1_1', 'logp r0, v2.x'),
                       ('vs_1_1; def c9, 1, 2, 3, 4', 'mul r0, v1, c9; frc r0.xy, r0')):
        t.vs(head + '; ' + io + code + end)
        stripes(t)
        yield head[:6] + ' ' + code, t.grab()


@scene
def assembled_pixel(t):
    """Shader model 1 and rare instructions."""
    d = t.d
    t.rs(7, 0, 22, 1)
    for k in range(4):
        d.SetTexture(k, t.tex(16, 16))
    d.SetPixelShaderConstantI(0, struct.pack('<8i', 5, 0, 1, 0, 3, 2, 2, 0), 2)
    t.pc(0, .3, .7, .5, 1., .1, .25, .5, .4)
    two = 'struct V { float4 p : POSITION; float4 c : COLOR0; float4 s : COLOR1; float4 t : TEXCOORD0; float4 u : TEXCOORD1; float4 v : TEXCOORD2; float4 w : TEXCOORD3; }; V main(float4 p : POSITION, float4 c : COLOR0, float4 t : TEXCOORD0) { V o; o.p = p; o.c = c; o.s = c.zyxw; o.t = t; o.u = t.yxzw; o.v = t * .5; o.w = float4(t.xy, 1, 1); return o; }'
    t.vs(two)
    bump = t.tex(16, 16, 60)
    t.rt(32, 32)
    for i in 1, 2:
        for k, v in (7, .1), (8, -.05), (9, .2), (10, .15), (22, .7), (23, .2):
            d.SetTextureStageState(i, k, f2i(v))
    for code in ('ps_1_1; tex t0; mul r0, t0, v0', 'ps_1_1; tex t0; tex t1; lrp r0, v0, t0, t1; add_x2 r0, r0, c0', 'ps_1_1; tex t0; add_sat r0, t0, -v0_bias; mul_x4 r0.rgb, r0, c0; +mov r0.a, 1-v0.a', 'ps_1_1; texcoord t0; mov r0, t0',
                 'ps_1_1; tex t0; dp3_d2 r0, t0_bx2, v0_bx2', 'ps_1_1; tex t0; add r0, v0, c1; cnd r0, r0.a, t0, v1', 'ps_1_1; tex t0; texbem t1, t0; mov r0, t1', 'ps_1_1; tex t0; texbeml t1, t0; mov r0, t1',
                 'ps_1_1; tex t0; texreg2ar t1, t0; mov r0, t1', 'ps_1_1; tex t0; texreg2gb t1, t0; mov r0, t1', 'ps_1_1; tex t0; texm3x2pad t1, t0_bx2; texm3x2tex t2, t0_bx2; mov r0, t2',
                 'ps_1_2; tex t0; texdp3 t1, t0; mov r0, t1', 'ps_1_2; tex t0; texm3x3pad t1, t0; texm3x3pad t2, t0; texm3x3 t3, t0; mov r0, t3', 'ps_1_1; tex t0; mov r0, t0; add r0, r0, r0; sub r0, r0, c0',
                 'ps_1_2; tex t0; texdp3tex t1, t0; mov r0, t1', 'ps_1_2; tex t0; texreg2rgb t1, t0; mov r0, t1', 'ps_1_2; tex t0; cmp r0, v0_bias, t0, v1', 'ps_1_1; tex t0; texkill t1; mov r0, t0', 'ps_1_2; tex t0; dp4 r0, t0, c0',
                 'ps_1_4; texld r0, t0; texcrd r1.rgb, t1; phase; texld r2, r1; mul r0.rgb, r0, r2; +mov r0.a, r2.a', 'ps_1_4; texld r0, t0; mul r0.rg, r0, c0; +mov r0.a, v0.a; mov r0.b, v0.b; mov r0.g, r0_bx2.r', 'ps_1_4; texcrd r0.rgb, t0; cnd r0.rgb, r0, v0, v1; +mov r0.a, c1.r',
                 'ps_1_4; texld r1, t0; texcrd r0.rgb, t1; bem r0.rg, c0, r1; phase; texld r2, r0; mov_x8_sat r0, r2', 'ps_1_4; texld r0, t0; texcrd r1.rgb, t1; phase; texkill r1; mov_d8 r0.rgb, r1; +mov r0.a, r1.b',
                 'ps_1_4; texld r0, t3_dw.xyw; mov r0, r0', 'ps_1_4; texcrd r5.rgb, t0; phase; texdepth r5; mov r0, v0'):
        t.ps(code)
        d.SetTexture(0, bump if 'bem' in code else t.tex(16, 16))
        if 'texm3x3tex' in code or 'texdepth' in code:
            continue
        t.quad(W=32, H=32, color=FOUR, s=.3, q=1.)
        yield code[:80] + '~4', t.grab()
    c = t.make('CreateCubeTexture', 8, 1, 0, 21, 1)
    for f in range(6):
        t.put_level(c, (f, 0), t.random_level(8, 8, 21), 8, 8, 21)
    d.SetTexture(3, c)
    t.vs(two.replace('o.w = float4(t.xy, 1, 1)', 'o.u = float4(1, .2, .1, .3); o.v = float4(.1, 1, .3, .2); o.w = float4(0, .2, 1, .5)'))
    for code in ('ps_1_1; tex t0; texm3x3pad t1, t0_bx2; texm3x3pad t2, t0_bx2; texm3x3tex t3, t0_bx2; mov r0, t3', 'ps_1_1; tex t0; texm3x3pad t1, t0_bx2; texm3x3pad t2, t0_bx2; texm3x3vspec t3, t0_bx2; mov r0, t3',
                 'ps_1_1; tex t0; texm3x3pad t1, t0_bx2; texm3x3pad t2, t0_bx2; texm3x3spec t3, t0_bx2, c0; mov r0, t3'):
        t.ps(code); t.quad(W=32, H=32, color=FOUR, s=.3, q=1.)
        yield code[:100] + '~4', t.grab()
    t.rt(32, 32, 116)
    sincos = 'def c6, -1.5500992e-006, -2.1701389e-005, 0.0026041667, 0.00026041668; def c7, -0.020833334, -0.12500000, 1.0, 0.50000000; '
    for code in ('ps_2_0; def c5, .5, 2, -1, 0; dcl t0; dcl v0; sub r0, t0, c5.x; cmp r0, r0, c0, v0; mov oC0, r0', 'ps_2_0; ' + sincos + 'dcl t0; mov r0, t0; sincos r1.xy, r0.x, c6, c7; mov r0.xy, r1; mov oC0, r0',
                 'ps_2_0; dcl t0; dcl v0; mov r1, c0; mov r2, v0; dp2add r0, t0, r2, r1.y; mov oC0, r0', 'ps_2_0; dcl t0; dcl v0; mul_sat r0, t0, c1.w; mul_pp r0, r0, v0; mov oC0, r0', 'ps_2_x; dcl t0; dcl v0; mov r1, v0; setp_lt p0, t0, r1; mov r0, t0; (p0) mov r0, c0; mov oC0, r0',
                 'ps_2_x; dcl t0; dcl v0; mov r0, t0; mov r1, c0; if_lt r0.x, c0.y; mov r0, r1; else; mul r0, r0, r0; endif; mov oC0, r0', 'ps_3_0; dcl_texcoord v0; mov r0, v0; rep i0; add r0, r0, c1; break_gt r0.x, c0.w; endrep; mov oC0, r0',
                 'ps_3_0; defi i2, 2, 0, 1, 0; dcl_texcoord0 v0; dcl_color v1; mov r0, v0; loop aL, i2; add r0, r0, v0[aL]; endloop; mov oC0, r0', 'ps_3_0; dcl_texcoord v0; mov r0, v0; mov r1, c0_abs; add r0, -r0_abs, r1; mov oC0, r0'):
        t.vs(target='vs_3_0' if 'ps_3' in code else 'vs_2_0')
        t.ps(code); t.quad(W=32, H=32, color=FOUR, s=.3, q=.8)
        yield code[:80], t.grab()


@scene
def fog(t):
    d = t.d
    t.rs(7, 0, 22, 1, 28, 1, 34, 0x00ff8040)
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; float f : FOG; }; V main(float4 p : POSITION, float4 c : COLOR0, float4 t : TEXCOORD0) { V o; o.p = p; o.c = c; o.f = t.x * 1.4 - .2; return o; }')
    t.ps(); t.rt(); t.quad(color=0xff0040ff)
    yield 'from the vertex shader', t.grab()
    t.rs(27, 1, 19, 5, 20, 6); t.quad(color=0x800040ff); t.rs(27, 0)
    yield 'blended', t.grab()
    for mode, a, b, den in (3, .2, .8, 1.), (1, 0., 1., 2.), (2, 0., 1., 2.):
        t.vs(); t.rs(35, mode, 36, a, 37, b, 38, den); t.rt()
        d.DrawPrimitiveUP(5, 2, t.verts(SLOPE), STRIDE)
        yield 'pixel fog mode %d' % mode, t.grab()
        d.DrawPrimitiveUP(5, 2, t.verts([(x * w, y * w, z * w, w, *r) for w, (x, y, z, _, *r) in zip((1, 3, 1, 3), SLOPE)]), STRIDE)
        yield 'pixel fog mode %d, perspective~2' % mode, t.grab()
        d.SetTransform(3, struct.pack('<16f', 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.01, 1, 0, 0, -.101, 0))
        d.DrawPrimitiveUP(5, 2, t.verts([(x * w, y * w, z * w, w, *r) for w, (x, y, z, _, *r) in zip((.1, .8, .1, .8), SLOPE)]), STRIDE)
        d.SetTransform(3, struct.pack('<16f', 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
        yield 'pixel fog mode %d, projection~2' % mode, t.grab()
    t.vs(target='vs_3_0'); t.ps(target='ps_3_0'); t.rt()
    d.DrawPrimitiveUP(5, 2, t.verts(SLOPE), STRIDE)
    yield 'model 3', t.grab()


@scene
def clip_planes(t):
    d = t.d
    t.rs(7, 0, 22, 1); t.vs(); t.ps(); t.rt()
    d.SetClipPlane(0, struct.pack('<4f', 1, .3, 0, .2)); d.SetClipPlane(1, struct.pack('<4f', -.4, 1, 0, .5)); d.SetClipPlane(3, struct.pack('<4f', 0, -1, 0, .7))
    t.rs(152, 1); t.quad(color=0xffff0000)
    yield 'one', t.grab()
    t.rt(); t.rs(152, 11); t.quad(color=0xff00ff00)
    yield 'three', t.grab()
    t.rt(); t.rs(152, 0); t.quad(color=0xff00ffff)
    yield 'none', t.grab()


# ---------------------------------------------------------------- scenes: without shaders
FVF_TL = 0x004 | 0x40 | 0x80 | 0x200                # XYZRHW, diffuse, specular, two texture coordinates


@scene
def transformed_vertices(t):
    d = t.d
    t.rs(7, 0, 22, 1, 137, 0); d.SetFVF(FVF_TL); d.SetTexture(0, t.tex(16, 16)); t.rt(); t.depth()

    def quad(x0, y0, x1, y1, z=.5, rhw=1., c=0xffffffff, s=0):
        d.DrawPrimitiveUP(5, 2, b''.join(struct.pack('<4f2I4f', x, y, z, rhw, c, s, u, v, v, u) for x, y, u, v in ((x0, y0, 0, 0), (x1, y0, 1, 0), (x0, y1, 0, 1), (x1, y1, 1, 1))), 40)
    quad(-.5, -.5, 63.5, 63.5)
    yield 'texture by default', t.grab()
    quad(10, 10, 20, 20.5, c=0xff80ff40)
    quad(30, 5, 50, 25, rhw=.25)
    yield 'modulated', t.grab()
    d.SetViewport(struct.pack('<4I2f', 8, 4, 40, 50, .2, .7))
    t.rs(7, 1)
    quad(0, 0, 64, 30, z=.3, c=0xffff0000)
    quad(0, 0, 40, 64, z=.4, c=0xff00ff00)
    quad(20, 0, 60, 64, z=.1, c=0xff0000ff)
    yield 'in a viewport, with depth', t.grab()
    d.SetViewport(struct.pack('<4I2f', 0, 0, 64, 64, 0., 1.))
    t.rs(7, 0, 28, 1, 34, 0xff4080)
    quad(0, 0, 64, 64, s=0x40000000)
    yield 'fog from the specular alpha', t.grab()
    t.rs(28, 0, 29, 1)
    quad(0, 0, 64, 64, s=0x40ff8000, c=0xff404040)
    yield 'specular added', t.grab()
    t.rs(29, 0)
    t.ps('float4 main(float4 c : COLOR0, float4 s : COLOR1, float4 t : TEXCOORD0, float4 u : TEXCOORD1) : COLOR { return c * .4 + s * .3 + t * .2 + u * .1; }')
    quad(0, 0, 64, 64, s=0x40ff8000, c=0xff80c040)
    yield 'with a pixel shader', t.grab()
    d.SetPixelShader(None)
    t.vs(); d.SetFVF(FVF_TL)                        # the shader is not used for transformed vertices
    quad(0, 0, 64, 64)
    yield 'vertex shader ignored', t.grab()


@scene
def texture_stages(t):
    d = t.d
    t.rs(7, 0, 22, 1, 137, 0, 60, 0x60c08040); d.SetFVF(FVF_TL); t.rt()
    for i in range(3):
        d.SetTexture(i, t.tex(16, 16)); t.ss(i, 5, 1, 6, 1)
    q = b''.join(struct.pack('<4f2I4f', x, y, .5, 1, c, s, u, v, v, u) for x, y, u, v, c, s in ((-.5, -.5, 0, 0, FOUR[0], FOUR[1]), (63.5, -.5, 1, 0, FOUR[1], FOUR[2]), (-.5, 63.5, 0, 1, FOUR[2], FOUR[3]), (63.5, 63.5, 1, 1, FOUR[3], FOUR[0])))
    draw = lambda: d.DrawPrimitiveUP(5, 2, q, 40)

    def stage(i, *kv):
        for k, v in zip(kv[::2], kv[1::2]):
            d.SetTextureStageState(i, k, f2i(v) if isinstance(v, float) else v)
    draw()
    yield 'default', t.grab()
    for op in [*range(2, 17), *range(18, 22), 24, 25, 26]:
        stage(0, 1, op, 2, 2, 3, 0, 26, 3, 4, 2, 5, 2, 6, 0)
        draw()
        yield 'colour op %d~3' % op, t.grab()
        if op not in (18, 19, 20, 21, 24):
            stage(0, 1, 4, 4, op, 27, 3)
            draw()
            yield 'alpha op %d~3' % op, t.grab()
    for a in (0, 1, 2, 3, 4, 6, 0x10, 0x12, 0x20, 0x22, 0x33):
        stage(0, 1, 2, 2, a, 4, 2, 5, a & 0x1f, 32, 0x80402010)
        draw()
        yield 'argument %x' % a, t.grab()
    stage(0, 1, 4, 2, 2, 3, 0, 4, 2, 5, 2); stage(1, 1, 7, 2, 2, 3, 1, 4, 4, 5, 2, 6, 1, 11, 1)
    draw()
    yield 'two stages', t.grab()
    stage(1, 11, 0); draw()
    yield 'same coordinates', t.grab()
    stage(0, 28, 5); stage(1, 2, 5, 3, 2, 28, 1); draw()
    yield 'temporary register~2', t.grab()
    stage(0, 28, 1); stage(1, 1, 13, 2, 2, 3, 1); stage(2, 1, 5, 2, 2, 3, 1, 4, 3, 5, 2, 6, 1, 11, 0); draw()
    yield 'three stages~3', t.grab()
    d.SetTexture(1, None); draw()
    yield 'stage without its texture~3', t.grab()
    d.SetTexture(0, t.tex(16, 16, 60)); d.SetTexture(1, t.tex(16, 16)); stage(2, 1, 1)
    stage(0, 1, 22, 2, 2, 3, 1, 4, 3, 6, 1, 7, .1, 8, -.05, 9, .2, 10, .15); stage(1, 1, 2, 2, 2, 4, 1, 11, 1); draw()
    yield 'bump map~4', t.grab()[:, :, :3]          # Direct3D also sets alpha to 1 here


@scene
def fixed_vertices(t):
    d = t.d
    t.rs(7, 0, 22, 1); t.rt()
    mat = lambda *r: struct.pack('<16f', *[float(x) for x in r])
    a, b = math.cos(.4), math.sin(.4)
    world, view = mat(a, 0, b, 0, 0, 1.3, 0, 0, -b, 0, a, 0, .1, -.1, .2, 1), mat(1, 0, 0, 0, 0, a, -b, 0, 0, b, a, 0, 0, 0, 3, 1)
    d.SetTransform(256, world); d.SetTransform(2, view); d.SetTransform(3, mat(2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 10 / 9.5, 1, 0, 0, -5 / 9.5, 0))
    # a bulging sheet of 8 x 8 squares: position, normal, two colours, coordinates
    v, ix = [], []
    for y in range(9):
        for x in range(9):
            p = (x / 4 - 1, y / 4 - 1)
            n = np.array([p[0] * .8, p[1] * .8, -1.])
            n /= np.linalg.norm(n)
            v.append(struct.pack('<6f2I3f', *p, (p[0] ** 2 + p[1] ** 2) * .4, *n, int(t.rng.integers(1 << 32)) | 0xff000000, int(t.rng.integers(1 << 32)), x / 8, y / 8, x * y / 64))
            if x < 8 and y < 8:
                k = 9 * y + x
                ix += [k, k + 1, k + 9, k + 9, k + 1, k + 10]
    d.SetFVF(0x002 | 0x10 | 0x40 | 0x80 | 0x100 | 1 << 16)
    d.SetStreamSource(0, t.buffer(b''.join(v)), 0, 44)
    d.SetIndices(t.buffer(struct.pack('<%dH' % len(ix), *ix), 101))
    t.depth(); t.rs(7, 1)

    def draw():
        d.Clear(0, None, 3, 0xff000000, 1.0, 0)
        d.DrawIndexedPrimitive(4, 0, 0, 81, 0, 128)
        return t.grab()
    t.rs(137, 0)
    yield 'transform, vertex colours', draw()
    d.SetTexture(0, t.tex(16, 16)); t.ss(0, 5, 2, 6, 2)
    yield 'textured~3', draw()
    d.SetTransform(16, mat(1.5, .3, 0, 0, -.3, 2, 0, 0, .2, .1, 1, 0, 0, 0, 0, 1))
    for n in 2, 3:
        d.SetTextureStageState(0, 24, n)
        yield 'texture matrix, %d~3' % n, draw()
    d.SetTransform(16, mat(1.5, .3, .2, 0, -.3, 2, .4, 0, .2, .1, 1, 0, 0, 0, 0, 1)); d.SetTextureStageState(0, 24, 3 | 256)
    yield 'projected~3', draw()
    d.SetTextureStageState(0, 24, 0)
    d.SetTransform(16, mat(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    for g in 1, 2, 3:
        d.SetTextureStageState(0, 11, g << 16)
        yield 'generated coordinates %d~3' % g, draw()
    d.SetTextureStageState(0, 11, 0); d.SetTexture(0, None)
    d.SetTextureStageState(0, 1, 2); d.SetTextureStageState(0, 2, 0)
    t.rs(137, 1)
    f = lambda *x: struct.pack('<%df' % len(x), *[float(q) for q in x])
    d.SetMaterial(f(.8, .6, .4, 1, .3, .5, .2, 1, .9, .9, .7, 1, .05, 0, .1, 1, 12))
    yield 'no lights', draw()
    t.rs(139, 0xff404080)
    yield 'ambient', draw()
    light = lambda ty, dif, spe, amb, pos, dr, rng=100, fall=1, a0=1, a1=0, a2=0, th=.4, ph=1.: struct.pack('<I', ty) + f(*dif, 1, *spe, 1, *amb, 1, *pos, *dr, rng, fall, a0, a1, a2, th, ph)
    d.SetLight(0, light(3, (1, .9, .8), (1, 1, 1), (.1, .1, .2), (0, 0, 0), (.3, -.5, 1))); d.LightEnable(0, 1)
    yield 'directional', draw()
    t.rs(145, 0)
    yield 'directional, material~2', draw()
    t.rs(29, 1)
    yield 'specular~4', draw()
    t.rs(142, 0)
    yield 'specular, distant viewer~4', draw()
    t.rs(143, 1)
    yield 'normalized~4', draw()
    d.LightEnable(0, 0)
    d.SetLight(1, light(1, (1, .5, .5), (0, 1, 0), (0, 0, .2), (.5, .5, -1), (0, 0, 1), 3, 1, .2, .3, .4)); d.LightEnable(1, 1)
    yield 'point~4', draw()
    d.LightEnable(1, 0)
    for fall in 1., 2.5:                            # no inner cone: this PC's driver lets the light grow beyond 1 there, against the documentation
        d.SetLight(2, light(2, (1, 1, .5), (.5, 0, 0), (0, .1, 0), (0, 0, -2), (.1, .1, 1), 10, fall, 1, 0, 0, 0., .9)); d.LightEnable(2, 1)
        yield 'spot, falloff %g~6' % fall, draw()
    d.LightEnable(1, 1); d.LightEnable(0, 1)
    yield 'three lights~6', draw()
    t.rs(145, 1, 146, 2, 147, 1, 148, 2)
    yield 'colours of the vertices as material~6', draw()
    t.rs(29, 0, 137, 0, 28, 1, 34, 0x80a0ff)
    for m, a0, b0, den in (3, 2., 4., 1.), (1, 0., 0., .4), (2, 0., 0., .4):
        for r in 0, 1:
            t.rs(140, m, 48, r, 36, a0, 37, b0, 38, den)
            yield 'vertex fog %d range %d~2' % (m, r), draw()
        t.rs(140, 0, 35, m)
        yield 'pixel fog %d~2' % m, draw()
        t.rs(35, 0)
    t.rs(28, 0)
    t.ps('float4 main(float4 c : COLOR0, float4 t : TEXCOORD0) : COLOR { return c * .5 + t * .5; }')
    yield 'with a pixel shader~2', draw()
    d.SetPixelShader(None)
    t.vs('struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; }; V main(float4 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) { V o; o.p = float4(p.xy, .5, 1); o.c = c; o.t = t; return o; }')
    d.SetTexture(0, t.tex(16, 16)); d.SetTextureStageState(0, 1, 4); d.SetTextureStageState(0, 2, 2)
    yield 'with a vertex shader~3', draw()
    d.SetVertexShader(None); d.SetTexture(0, None); d.SetTextureStageState(0, 1, 2); d.SetTextureStageState(0, 2, 0)
    t.rs(157, 1, 154, .5, 158, 0., 159, 0., 160, 1.)
    d.Clear(0, None, 3, 0xff000000, 1.0, 0); d.DrawPrimitive(1, 0, 81)
    yield 'points that shrink with distance', t.grab()


@scene
def texkill_and_indexing(t):
    t.rs(22, 1, 7, 0); t.rt(8, 8, 116, clear=0)
    for ver in 'ps_2_0; dcl t0', 'ps_2_x; dcl t0', 'ps_3_0; dcl_texcoord v0':
        new = '3_0' in ver
        for v in (1, 1, 1, 1), (-1, 1, 1, 1), (1, -1, 1, 1), (1, 1, -1, 1), (1, 1, 1, -1):
            for m in ('', '.xy', '.x', '.zw', '.y') if new else ('',):
                t.vs(target='vs_3_0' if new else 'vs_2_0')
                t.ps(ver + '; def c0, %d, %d, %d, %d; mov r0, c0; texkill r0%s; mov oC0, %s' % (*v, m, 'v0' if new else 't0'))
                t.d.Clear(0, None, 1, 0, 1., 0); t.quad(W=8, H=8, q=1.)
                yield '%s texkill%s %s' % (ver[:6], m, v), bool(t.grab()[2, 2, 3])
    t.vc(0, *[i // 4 + 1. for i in range(1024)])
    head = 'struct V { float4 p : POSITION; float4 t : TEXCOORD0; }; V main(float4 p : POSITION, float4 t : TEXCOORD0) { V o; o.p = p; o.t = k[t.x]; return o; }'
    for h in 'vs_2_0', 'vs_3_0':
        t.ps(PS_UV, h.replace('v', 'p'))
        for idx in 0., 5., 255., 256., 260., 300., -1., -5., 1000.:
            t.vs('float4 k[%d] : register(c0); ' % (256 if '3' in h else 200) + head, h)
            t.quad(W=8, H=8, uv=(idx, 0, idx, 0))
            yield '%s constant %g' % (h, idx), t.grab()
        for i in range(-1, 6):
            t.vs('static const float4 k[4] = {{.1, .2, .3, .4}, {1, 2, 3, 4}, {5, 6, 7, 8}, {9, 1, 2, 3}}; ' + head, h)
            t.quad(W=8, H=8, uv=(i, 0, i, 0))
            yield '%s defined constant %d' % (h, i), t.grab()


# ---------------------------------------------------------------- scenes: the game's shaders
def game_shaders():
    """The bytecode the game creates its shaders from: {name: code}. Made by one run of the game built with
    TAG=d3d EXTRA_CFLAGS=-DD3D_DUMP bash build_pc.sh, with SPORE_USER=build/user_d3d."""
    import glob
    return {os.path.basename(p)[:-4]: open(p, 'rb').read() for p in sorted(glob.glob('build/user_d3d/d3d_shaders/*.bin'))}


def declared(code):
    """dcl instructions: (register type, number, usage, index, sampler type, position in the code)."""
    w, k, out = struct.unpack('<%dI' % (len(code) // 4), code), 1, []
    while w[k] != 0xffff:
        op = w[k]
        if op & 0xffff == 31:
            a, b = w[k + 1], w[k + 2]
            out.append(((b >> 28 & 7) | (b >> 8 & 0x18), b & 0x7ff, a & 31, a >> 16 & 15, a >> 27 & 15, k))
        k += 1 + (op >> 16 & 0x7fff if op & 0xffff == 0xfffe else op >> 24 & 15)
    return out


USAGE = 'POSITION BLENDWEIGHT BLENDINDICES NORMAL PSIZE TEXCOORD TANGENT BINORMAL TESSFACTOR POSITIONT COLOR FOG DEPTH SAMPLE'.split()


def prepare_samplers(t):
    t.rs(7, 0, 22, 1)
    flat, cube, vol = t.tex(32, 32, 21, 0), t.make('CreateCubeTexture', 16, 1, 0, 21, 1), t.make('CreateVolumeTexture', 8, 8, 8, 1, 0, 21, 1)
    for f in range(6):
        t.put_level(cube, (f, 0), t.random_level(16, 16, 21), 16, 16, 21)
    raw = vol.LockBox(0, OUT(16), None, 0)
    t.api.write(int.from_bytes(raw[8:8 + t.api.P], 'little'), t.random_level(8, 64, 21))
    vol.UnlockBox(0)
    for i in [*range(16), *range(257, 261)]:
        t.ss(i, 5, 2, 6, 2, 7, 2)
    return {2: flat, 3: cube, 4: vol}


@scene
def pixel_shaders_of_the_game(t, point=0):
    d = t.d
    kinds = prepare_samplers(t)
    for i in range(16 if point else 0):
        t.ss(i, 5, 1, 6, 1, 7, 0)
    t.pc(0, *[float(x) for x in t.rng.uniform(.05, 1, 896)])
    d.SetPixelShaderConstantI(0, struct.pack('<64i', *[3, 0, 1, 0] * 16), 16); d.SetPixelShaderConstantB(0, struct.pack('<16i', *[1, 0] * 8), 16)
    t.rt(16, 16, 116, clear=0)
    for name, code in game_shaders().items():
        ver, dcl = struct.unpack_from('<I', code)[0], declared(code)
        if ver >> 16 != 0xffff:
            continue
        new = ver >= 0xffff0300
        out = sorted({'%s%d' % (USAGE[u], n) if new else ('COLOR%d' if ty == 1 else 'TEXCOORD%d') % r for ty, r, u, n, _, _ in dcl if ty == 1 or ty == 3 and not new})
        body = ''.join('o.v%d = t.%s * %.2f + float4(%.2f, %.2f, 0, .1);' % (k, ('xyzw', 'yxwz', 'yyxz', 'wxyz')[k % 4], .3 + .1 * k, .1 * k, .05 * k) for k, _ in enumerate(out))
        t.vs('struct V { float4 p : POSITION; %s }; V main(float4 p : POSITION, float4 t : TEXCOORD0) { V o; o.p = p; %s return o; }' % (''.join('float4 v%d : %s;' % x for x in enumerate(out)), body), 'vs_3_0' if new else 'vs_2_0')
        t.ps(code)
        for ty, r, _, _, s, _ in dcl:
            if ty == 10:
                d.SetTexture(r, kinds[s])
        d.Clear(0, None, 1, 0, 1., 0)
        t.quad(W=16, H=16, s=.6, q=.8)
        yield '%s (%d words)~30' % (name, len(code) // 4), t.grab()


@scene
def pixel_shaders_of_the_game_unfiltered(t):
    yield from pixel_shaders_of_the_game(t, 1)


@scene
def vertex_shaders_of_the_game(t):
    """Their position goes to a texture coordinate and four corners of the picture are the real position, so every output can be read back."""
    d = t.d
    kinds = prepare_samplers(t)
    t.rt(16, 16, 116, clear=0)
    d.SetVertexShaderConstantI(0, struct.pack('<64i', *[3, 0, 1, 0] * 16), 16); d.SetVertexShaderConstantB(0, struct.pack('<16i', *[1, 0] * 8), 16)
    t.vc(0, *[float(x) for x in t.rng.uniform(-1, 1, 1024)])
    for name, code in game_shaders().items():
        ver, dcl = struct.unpack_from('<I', code)[0], declared(code)
        if ver != 0xfffe0300:
            continue
        w = list(struct.unpack('<%dI' % (len(code) // 4), code))
        ins, outs = [x for x in dcl if x[0] == 1], [x for x in dcl if x[0] == 6]
        used = {x[1] for x in outs}
        free_in, free_out = min(set(range(16)) - {x[1] for x in ins}), min(set(range(12)) - used, default=None)
        if free_out is None or len(outs) > 10:        # Direct3D wants one register to spare
            continue
        sem = []
        for _, r, u, n, _, k in outs:
            if u == 0 and n == 0:
                w[k + 1] = 0x80000000 | 5 | 15 << 16
                u, n = 5, 15
            if u != 4:
                sem.append('%s%d' % (USAGE[u], n))
        head = [0x0200001f, 0x80000000 | 5 | 14 << 16, 0x900f0000 | free_in, 0x0200001f, 0x80000000, 0xe00f0000 | free_out]
        code = struct.pack('<%dI' % (len(w) + 9), w[0], *head, *w[1:-1], 0x02000001, 0xe00f0000 | free_out, 0x90e40000 | free_in, 0xffff)
        t.vs(code)
        t.decl([(0, 0, 3, 0, 5, 14)] + [(0, 16 * (i + 1), 3, 0, u, n) for i, (_, _, u, n, _, _) in enumerate(ins)])
        data = b''
        for x, y in (-1, 1), (1, 1), (-1, -1), (1, -1):
            data += struct.pack('<4f', x, y, .5, 1)
            for _, _, u, n, _, _ in ins:
                data += (t.rng.integers(0, 12, 4) if u == 2 else t.rng.uniform(0, 1, 4) if u in (1, 10) else t.rng.uniform(-1, 1, 4)).astype('<f4').tobytes()
        for ty, r, _, _, s, _ in dcl:
            if ty == 10:
                d.SetTexture(257 + r, kinds[s])
        for part in range(0, len(sem), 8):
            some = sem[part:part + 8]
            t.ps('float4 main(%s) : COLOR { return %s; }' % (', '.join('float4 v%d : %s' % x for x in enumerate(some)), ' + '.join('v%d * %.2f' % (i, 1 - .11 * i) for i in range(len(some)))), 'ps_3_0')
            d.Clear(0, None, 1, 0, 1., 0)
            d.DrawPrimitiveUP(5, 2, data, 16 * (len(ins) + 1))
            yield '%s (%d words) %s~5' % (name, len(code) // 4, ' '.join(some)), t.grab()


# ---------------------------------------------------------------- scenes: objects and state
@scene
def state_blocks(t):
    d = t.d
    t.vs(); t.ps(); t.rs(7, 0, 22, 1)
    a, b = t.tex(16, 16), t.tex(16, 16)
    four = lambda *v: struct.pack('<%df' % len(v), *v)
    word = lambda x: struct.unpack('<I', x)[0]

    def held(x):
        if x:
            x.Release()
        return bool(x)

    def state():
        return dict(blend=word(d.GetRenderState(27, OUT(4))), dest=word(d.GetRenderState(20, OUT(4))), cull=word(d.GetRenderState(22, OUT(4))), fog=word(d.GetRenderState(28, OUT(4))), min=word(d.GetSamplerState(0, 6, OUT(4))),
                    wrap=word(d.GetSamplerState(0, 1, OUT(4))), stage=word(d.GetTextureStageState(0, 1, OUT(4))), pc=d.GetPixelShaderConstantF(0, OUT(16), 1).hex(), vc=d.GetVertexShaderConstantF(0, OUT(16), 1).hex(),
                    viewport=d.GetViewport(OUT(24)).hex(), scissor=d.GetScissorRect(OUT(16)).hex(), fvf=word(d.GetFVF(OUT(4))), world=d.GetTransform(2, OUT(64))[:8].hex(), freq=word(d.GetStreamSourceFreq(1, OUT(4))),
                    tex=held(d.GetTexture(0, OUT('Texture'))), ps=held(d.GetPixelShader(OUT('Shader'))), vs=held(d.GetVertexShader(OUT('Shader'))), ib=held(d.GetIndices(OUT('Buffer'))), clip=d.GetClipPlane(0, OUT(16)).hex(),
                    light=word(d.GetLight(0, OUT(104))[4:8]), material=d.GetMaterial(OUT(68))[:4].hex())
    ib = t.buffer(bytes(8), 101)

    def change(k):
        t.rs(27, k, 20, 2 + k, 22, 1 + k % 3, 28, k); t.ss(0, 6, 1 + k % 2, 1, 1 + k); d.SetTextureStageState(0, 1, 2 + k); t.pc(0, *[k + .5] * 4); t.vc(0, *[k + .25] * 4)
        d.SetViewport(struct.pack('<4I2f', k, k, 20 + k, 20, 0., 1.)); d.SetScissorRect(struct.pack('<4i', k, 1, 20 + k, 9)); d.SetFVF(0x42 if k & 1 else 0x142); d.SetTransform(2, four(*[k + float(i) for i in range(16)]))
        d.SetTexture(0, a if k & 1 else None); d.SetPixelShader(None) if k & 1 else t.ps(); d.SetVertexShader(None) if k & 1 else t.vs(); d.SetStreamSourceFreq(1, 1 + k)
        d.SetIndices(ib if k & 1 else None); d.SetClipPlane(0, four(k, 1, 2, 3)); d.SetLight(0, struct.pack('<I25f', 3, *[k / 8.] * 25)); d.SetMaterial(four(*[k / 9.] * 17))
    for ty in 1, 2, 3:
        change(1)
        s = t.own(d.CreateStateBlock(ty, OUT('State')))
        change(2)
        s.Apply()
        yield 'type %d apply' % ty, state()
        change(4); s.Capture(); change(3); s.Apply()
        yield 'type %d capture' % ty, state()
    change(1)
    d.BeginStateBlock()
    t.rs(27, 7); t.ss(0, 6, 2); d.SetTexture(0, b); t.pc(0, 9., 9., 9., 9.); d.SetIndices(None); d.SetVertexShader(None); d.SetTransform(2, four(*[float(i) for i in range(16)]))
    s = t.own(d.EndStateBlock(OUT('State')))
    yield 'recording does not apply', state()
    change(2); s.Apply()
    yield 'recorded block', state()
    change(1); s.Capture(); change(2); s.Apply()
    yield 'recorded block, captured', state()
    x = t.tex(16, 16)                               # a block keeps its objects alive
    t.objects.remove(x)
    d.SetViewport(struct.pack('<4I2f', 0, 0, 64, 64, 0., 1.))
    t.vs(); t.ps(PS_TEX); t.rs(27, 0, 28, 0, 22, 1); t.ss(0, 1, 1); d.SetTexture(0, x); t.decl(DECL); d.SetStreamSourceFreq(1, 1)
    s = t.own(d.CreateStateBlock(1, OUT('State')))
    d.SetTexture(0, None)
    x.Release()
    s.Apply(); t.rt(); t.quad()
    yield 'texture held by a block', t.grab()


@scene
def getters(t):
    d = t.d
    word = lambda x: struct.unpack('<I', x)[0]
    yield 'render states', {i: word(d.GetRenderState(i, OUT(4))) for i in [7, 8, 9, 14, 15, 16, 19, 20, 22, 23, 24, 25, 26, 27, 28, 29, 34, 35, 36, 37, 38, 48, *range(52, 61), *range(128, 138), *range(139, 149), *range(151, 164), 166, 167, 168, *range(170, 210)] if i not in (144, 149, 150, 153, 177, 196, 197)}
    yield 'sampler states', [[word(d.GetSamplerState(i, k, OUT(4))) for k in range(1, 14)] for i in (0, 5, 15, 257)]
    yield 'stage states', [[word(d.GetTextureStageState(i, k, OUT(4))) for k in (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 22, 23, 24, 26, 27, 28, 32)] for i in range(8)]
    m = struct.pack('<17f', *[float(x) for x in t.rng.uniform(0, 1, 17)])
    d.SetMaterial(m)
    yield 'material', d.GetMaterial(OUT(68)) == m
    light = struct.pack('<I25f', 1, *[float(x) for x in t.rng.uniform(0, 1, 25)])
    d.SetLight(1, light); d.LightEnable(1, 1)
    yield 'light', (d.GetLight(1, OUT(104)) == light, d.GetLightEnable(1, OUT(4)) != bytes(4))
    a, b = [struct.pack('<16f', *[float(x) for x in t.rng.uniform(-1, 1, 16)]) for _ in range(2)]
    d.SetTransform(2, a); d.MultiplyTransform(2, b)
    yield 'transform', np.frombuffer(d.GetTransform(2, OUT(64)), '<f4').reshape(4, 4, 1)
    d.SetVertexShaderConstantI(2, struct.pack('<4i', 1, 2, 3, 4), 1); d.SetPixelShaderConstantI(2, struct.pack('<4i', 5, 6, 7, 8), 1)
    d.SetVertexShaderConstantB(2, struct.pack('<2i', 1, 0), 2); d.SetPixelShaderConstantB(2, struct.pack('<2i', 0, 1), 2)
    yield 'constants', (d.GetVertexShaderConstantI(2, OUT(16), 1), d.GetPixelShaderConstantI(2, OUT(16), 1), d.GetVertexShaderConstantB(2, OUT(8), 2), d.GetPixelShaderConstantB(2, OUT(8), 2))
    code = hlsl(PS_TEX, 'ps_2_0')
    s = t.ps(PS_TEX)
    yield 'shader code size', s.GetFunction(None, OUT(4))
    yield 'shader code', s.GetFunction(OUT(len(code)), struct.pack('<I', len(code))) == code
    t.decl(DECL)
    x = d.GetVertexDeclaration(OUT('Decl'))
    yield 'declaration', x.GetDeclaration(OUT(32), OUT(4))
    x.Release()
    vb = t.buffer(bytes(400))
    d.SetStreamSource(3, vb, 16, 20)
    r = d.GetStreamSource(3, OUT('Buffer'), OUT(4), OUT(4))
    yield 'stream', (r[0].ptr == vb.ptr, r[1:])
    r[0].Release()
    q = t.tex(8, 8)
    e = q.GetSurfaceLevel(0, OUT('Surface'))
    yield 'types', (q.GetType(), e.GetType(), vb.GetType())
    e.Release()
    bad = t.tex(16, 16)
    yield 'refusals', [x >> 31 for x in (bad.LockRect(3, bytes(16), None, 0), bad.GetLevelDesc(4, bytes(32)), d.SetRenderTarget(0, None), d.CreateQuery(77, None))]


@scene
def queries(t):
    d = t.d
    t.vs(); t.ps(); t.rs(22, 1); t.rt(); t.depth()

    def wait(q):
        for _ in range(500):
            p = t.api.put(bytes(4))
            if t.api.method(q.ptr, INDEX['Query']['GetData'], [p, 4, 1]) == 0:
                return struct.unpack('<I', t.api.get(p, 4))[0]
            time.sleep(.002)
    q = t.own(d.CreateQuery(9, OUT('Query')))
    for box in (0, 0, 64, 64), (3, 5, 20, 9), (0, 0, 0, 0):
        q.Issue(2)
        t.quad(*box, z=.5)
        q.Issue(1)
        yield 'occlusion %s' % (box,), wait(q)
    q.Issue(2); t.quad(z=.7); t.quad(0, 0, 8, 8, z=.1); q.Issue(1)
    yield 'occlusion with depth', wait(q)
    e = t.own(d.CreateQuery(8, OUT('Query')))
    e.Issue(1)
    yield 'event', (wait(e), q.GetDataSize(), e.GetDataSize(), q.GetType(), e.GetType())
    a, b = t.own(d.CreateQuery(9, OUT('Query'))), t.own(d.CreateQuery(9, OUT('Query')))
    d.Clear(0, None, 2, 0, 1.0, 0)
    a.Issue(2); t.quad(0, 0, 10, 10); b.Issue(2); t.quad(20, 0, 30, 10, z=.4); a.Issue(1); t.quad(40, 0, 50, 5, z=.3); b.Issue(1)
    yield 'query begun inside another', (wait(a) >= 100, wait(b))      # the outer one should be 200, this PC's Direct3D says 100


@scene
def lifetime(t):
    d = t.d
    t.vs(); t.ps(PS_TEX); t.rs(7, 0, 22, 1); t.rt()

    def tex(**k):
        x = t.tex(16, 16, **k)
        t.objects.remove(x)
        return x
    x = tex(); d.SetTexture(0, x)
    yield 'release while bound', x.Release()
    t.quad()
    yield 'draw with it', t.grab()
    y = tex()
    s = y.GetSurfaceLevel(0, OUT('Surface'))
    s.Release()
    s = y.GetSurfaceLevel(0, OUT('Surface'))
    z = s.GetContainer(struct.pack('<IHH8B', 0x85c31227, 0x3de5, 0x4f00, 0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5), OUT('Texture'))      # IID_IDirect3DTexture9
    yield 'container', z.ptr == y.ptr if z else None
    d.SetTexture(0, z)
    z.Release(); y.Release()
    t.put_level(s, (), t.random_level(16, 16, 21), 16, 16, 21)
    t.quad()
    yield 'texture alive through its surface', t.grab()
    s.Release()
    vb = t.buffer(t.verts([(a, b, .5, 1, 0xffffff00, a, b, 0, 1) for a, b in ((-1, 1), (0, 1), (-1, 0), (0, 0))]))
    t.objects.remove(vb)
    d.SetStreamSource(0, vb, 0, STRIDE)
    vb.Release()
    d.DrawPrimitive(5, 0, 2)
    yield 'buffer released while bound', t.grab()
    p = d.CreatePixelShader(hlsl('float4 main() : COLOR { return float4(.2, .4, .6, .8); }', 'ps_2_0'), OUT('Shader'))
    d.SetPixelShader(p); p.Release(); t.quad(0, 0, 20, 20)
    yield 'shader released while bound', t.grab()
    r = d.CreateRenderTarget(32, 32, 21, 0, 0, 0, OUT('Surface'), None)
    d.SetRenderTarget(0, r); r.Release()
    d.Clear(0, None, 1, 0xff334455, 1.0, 0)
    yield 'target released while bound', t.grab()
    t.rt(); t.ps(PS_TEX)
    for k in range(40):                             # many textures coming and going, drawn once each
        x = tex(levels=0); d.SetTexture(0, x); x.Release(); t.quad(k, 0, k + 1, 64)
    yield 'short lives', t.grab()
    for k in range(40):                             # targets too: framebuffers must not outlive their textures
        x = t.make('CreateTexture', 16, 16, 1, 1, 21, 0)
        t.objects.remove(x)
        s = x.GetSurfaceLevel(0, OUT('Surface')); o = d.GetRenderTarget(0, OUT('Surface'))
        d.SetRenderTarget(0, s); d.Clear(0, None, 1, 0xff000000 | 0x050403 * k, 1.0, 0); d.SetRenderTarget(0, o)
        s.Release(); o.Release(); d.SetTexture(0, x); x.Release(); t.quad(k, 0, k + 1, 64)
        d.SetTexture(0, None)
    want = np.arange(40)[None, :, None] * np.array([3, 4, 5]) & 255                  # this PC's Direct3D itself gets some of these pixels wrong
    got = t.grab()
    yield 'short lived targets', t.api.name != 'port' or bool((np.abs(got[:, :40, :3].astype(int) - want) < 2).all())


# ---------------------------------------------------------------- running
def write_picture(path, *images):
    import gl
    rows = []
    for a in images:
        a = np.clip(np.nan_to_num(a.astype('f8')) * (255 if a.dtype.kind == 'f' else 1), 0, 255).astype('u1')
        a = np.repeat(a, 4 // a.shape[2] if a.shape[2] < 3 else 1, 2)[:, :, :3][:, :, ::-1 if images[0].dtype.kind == 'u' else 1]
        a = np.pad(a, ((0, 4), (0, 4), (0, 0)), constant_values=80)
        rows.append(a)
    p = np.kron(np.concatenate(rows, 1), np.ones((4, 4, 1), 'u1'))
    gl.write_png(path, p.shape[1], p.shape[0], np.concatenate([p, p[:, :, :1]], 2).tobytes())


def attempt(gen):
    try:
        return next(gen)
    except StopIteration:
        return None


def run(only, verbose, pictures):
    elf = [a for a in only if a.endswith('.elf')]
    only = [a for a in only if not a.endswith(('.elf', '.bin'))]
    real, port = Ctx(Real()), Ctx(Emulated(elf[0]) if elf else Native())
    look_up(real.api, port.api)
    total = failed = 0
    shots = os.environ.get('SHOTS', 'build/shots_d3d')
    for f in SCENES:
        if only and not any(o in f.__name__ for o in only):
            continue
        t0, bad, n = time.time(), [], 0
        real.begin(); port.begin()
        g = [f(real), f(port)]
        while True:
            a, b = attempt(g[0]), attempt(g[1])
            if a is None or b is None:
                if a or b:
                    bad.append('one side ended early')
                break
            n += 1
            (name, x), (name2, y) = a, b
            hx, hy = real.api.hrs, port.api.hrs
            real.api.hrs, port.api.hrs = [], []
            if [h[1] >> 31 for h in hx] != [h[1] >> 31 for h in hy]:
                bad.append('%s: calls returned %s / %s' % (name, *[' '.join('%s=%x' % h for h in q if h[1])[:200] for q in (hx, hy)]))
                continue
            worst, count = diff(x, y, name)
            if count or verbose:
                bad.append('%s%s: largest difference %s, %d pixels%s' % ('' if count else '  ok ', name, worst, count, ' of %d' % (x.shape[0] * x.shape[1]) if isinstance(x, np.ndarray) and x.ndim == 3 else ''))
                if count and pictures and isinstance(x, np.ndarray) and x.ndim == 3 and x.shape == y.shape:
                    os.makedirs(shots, exist_ok=True)
                    write_picture('%s/%s_%s.png' % (shots, f.__name__, ''.join(c if c.isalnum() else '_' for c in name)[:60]), x, y)
        wrong = [b for b in bad if '  ok ' not in b]
        total += n
        failed += len(wrong)
        print('%-24s %3d results, %d differ, %.1fs' % (f.__name__, n, len(wrong), time.time() - t0), flush=True)
        for b in bad:
            print('    ' + b)
        for c in real, port:                        # surfaces report the count of their texture in Direct3D, so only the port's are shown
            left, ok = c.end()
            if left and c is port or not ok:
                print('    %s: %s%s' % (c.api.name, 'still referenced %s ' % left if left else '', '' if ok else 'Reset failed'))
    print('%d results, %d differ' % (total, failed))
    return failed


if __name__ == '__main__':
    args = [a for a in sys.argv[1:] if a[0] != '-']
    sys.exit(run(args, '-v' in sys.argv, '-w' in sys.argv) != 0)
