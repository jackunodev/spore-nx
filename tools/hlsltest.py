"""Check D3DXCompileShader: compile HLSL with the port in the emulator and with this PC's d3dcompiler_47.dll, run both bytecodes on random
inputs and compare what they write; then translate the port's bytecode to GLSL and give that to the PC's OpenGL driver.
usage: hlsltest.py boot.elf image.bin [name part | fragments [name]]
  fragments: instead of the programs below, take the pieces of HLSL in the installed game's packages, each in a program of its own
SHOW=1 prints the bytecode as text. Files go to $SPORE_USER (build/user_hlsl)."""
import ctypes as C, glob, math, os, random, re, struct, sys, time
os.environ.setdefault('SPORE_USER', 'build/user_hlsl')
import unicorn.arm64_const as A
from bootcmp import Arm, SIZE, IMAGE_SIZE
from emu import Files, G, STACK, USER, GAME
BUF, X = 0x3000000, [getattr(A, 'UC_ARM64_REG_X%d' % k) for k in range(9)]

# ---------------------------------------------------------------- programs. The first ones are put together the way the game does it.
V_IN = 'struct cVertIn\n{\nfloat4 position : POSITION0;\nfloat4 normal : NORMAL0;\nint4 indices : BLENDINDICES0;\nfloat4 weights : BLENDWEIGHT0;\nfloat4 tangent : TANGENT0;\nfloat4 color : COLOR0;\nfloat2 texcoord0 : TEXCOORD0;\n};\n'
V_CUR = 'struct cVertCurrent\n{\nfloat4 position;\nfloat4 normal;\nint4 indices;\nfloat4 weights;\nfloat4 tangent;\nfloat4 color;\nfloat2 texcoord0;\nfloat3 texcoord1;\n};\n'
V_OUT = 'struct cVertOut\n{\nfloat4 position : POSITION;\nfloat4 diffuse : COLOR0;\nfloat2 texcoord0 : TEXCOORD0;\nfloat3 texcoord1 : TEXCOORD1;\n%s};\n'
V_MAIN = '''cVertOut main( cVertIn In )
{
cVertCurrent Current;
cVertOut Out;

Current.position = In.position;
Current.normal = In.normal;
Current.indices = In.indices;
Current.weights = In.weights;
Current.tangent = In.tangent;
Current.color = In.color;
Current.texcoord0 = In.texcoord0;
Current.texcoord1 = 0;
%s
Out.position = Current.position;
Out.diffuse = Current.color;
Out.texcoord0 = Current.texcoord0;
Out.texcoord1 = Current.texcoord1;
%s
return Out;
}
'''
GAME_VS = '''extern uniform float4x4 modelToClip : register(c0);
extern uniform float4x4 modelToWorld : register(c4);
extern uniform float4 lightDir : register(c8);
extern uniform float4 lightColor : register(c9);
extern uniform float4 ambient : register(c10);
extern uniform float4x3 bones[8] : register(c16);
''' + V_IN + V_CUR + V_OUT
SKIN = '''{ float3 p = 0, n = 0;
for (int i = 0; i < 4; i++) { p += mul(Current.position, bones[Current.indices[i]]) * Current.weights[i]; n += mul(Current.normal.xyz, (float3x3)bones[Current.indices[i]]) * Current.weights[i]; }
Current.position.xyz = p; Current.normal.xyz = n; }
'''
LIGHT = '''{ float3 n = normalize(mul(Current.normal.xyz, (float3x3)modelToWorld));
Current.color.rgb *= saturate(dot(n, lightDir.xyz)) * lightColor.rgb + ambient.rgb;
Current.texcoord1 = mul(Current.position, modelToWorld).xyz;
Current.position = mul(Current.position, modelToClip); }
'''
P_HEAD = '''extern uniform sampler Sampler0 : register(s0);
extern uniform sampler Sampler1 : register(s1);
extern uniform float4 tint : register(c0);
extern uniform float4 params : register(c1);
struct cFragIn
{
float4 color : COLOR0;
float4 texcoord0 : TEXCOORD0;
float4 texcoord1 : TEXCOORD1;
float3 normal : TEXCOORD2;
};
struct cFragCurrent
{
float4 color;
};
struct cFragOut
{
float4 color :COLOR0;
%s};
'''
P_MAIN = '''cFragOut main( cFragIn In )
{
cFragCurrent Current;
cFragOut Out;
Current.color = In.color;
%s
Out.color = Current.color;
%s
return Out;
}
'''
SURFACE = '''{ float4 a = tex2D(Sampler0, In.texcoord0.xy), b = tex2D(Sampler1, In.texcoord1.xy);
float3 n = normalize(In.normal), h = normalize(In.texcoord1.xyz + float3(0, 0, 1));
float s = pow(saturate(dot(n, h)), abs(params.x) * 32) * params.y;
Current.color = float4(lerp(a.rgb, b.rgb, params.z) * tint.rgb * In.color.rgb + s, a.a * In.color.a); }
'''
TESTS = [
 ('game minimal ps', 'ps_2_0', b'struct tFrag{'),            # these two are in the executable: see own_program()
 ('game minimal vs', 'vs_1_1', b'float4x4 clipSpaceMatrix'),
] + [('game skinning', p, GAME_VS % '' + V_MAIN % (SKIN + LIGHT, '')) for p in ('vs_1_1', 'vs_2_0', 'vs_2_a', 'vs_3_0')] + [
 ('game lighting, fog and size', 'vs_2_0', GAME_VS % 'float fog : FOG;\nfloat pointSize : PSIZE;\n' + V_MAIN % (LIGHT, 'Out.fog = saturate(Current.position.w * ambient.w);\nOut.pointSize = 4 + ambient.w;')),
] + [('game surface', p, P_HEAD % '' + P_MAIN % (SURFACE, '')) for p in ('ps_2_0', 'ps_2_a', 'ps_3_0')] + [
 ('game several targets and depth', 'ps_3_0', P_HEAD % 'float4 color1 :COLOR1;\nfloat depth :DEPTH;\n' + P_MAIN % (SURFACE, 'Out.color1 = float4(In.normal * 0.5 + 0.5, 1);\nOut.depth = In.texcoord0.z / In.texcoord0.w;')),
 ('preprocessor', 'ps_2_0', '#define SCALE(x) ((x) * 2.0 - 1.0)\n#define USE_A 1\n#if USE_A && !defined(NO)\n#define F a\n#else\n#define F b\n#endif\nfloat4 a : register(c3), b : register(c4); // comment\n/* more\n */ float4 main(float4 t : TEXCOORD0) : COLOR { return SCALE(t) * F; }'),
 ('row major', 'vs_2_0', 'row_major float4x4 m : register(c0); float3x3 n : register(c4); void main(float4 p : POSITION, float3 q : NORMAL, out float4 o : POSITION, out float3 r : TEXCOORD0) { o = mul(p, m); r = mul(n, q); }'),
 ('allocated constants', 'vs_2_0', 'float4x4 wvp; float3 eye; float2 scale[3]; static const float k = 0.25; struct L { float3 d; float4 c; }; L light[2];\nvoid main(float4 p : POSITION, float3 n : NORMAL, float2 t : TEXCOORD, out float4 o : POSITION, out float4 c : COLOR, out float2 u : TEXCOORD) { o = mul(wvp, p); c = 0; for (int i = 0; i < 2; i++) c += max(0, dot(n, light[i].d)) * light[i].c; c.a = length(eye - p.xyz) * k; u = t * scale[1] + scale[2]; }'),
 ('constant loop', 'ps_3_0', 'sampler2D s : register(s0); float4 off[8] : register(c0); float4 main(float2 t : TEXCOORD0) : COLOR { float4 r = 0; [loop] for (int i = 0; i < 8; i++) r += tex2Dlod(s, float4(t + off[i].xy, 0, 0)) * off[i].z; return r / 8; }'),
 ('branches', 'ps_3_0', 'sampler2D s : register(s0); float4 k : register(c0); float4 main(float2 t : TEXCOORD0, float4 c : COLOR0) : COLOR { float4 r = c; if (t.x > k.x) { r = tex2Dlod(s, float4(t, 0, 1)); if (r.x < k.y) r.yz = 1 - r.yz; } else r *= k; return r; }'),
 ('loop with exit', 'ps_3_0', 'float4 k : register(c0); float4 main(float2 t : TEXCOORD0) : COLOR { float2 z = 0; float n = 0; for (int i = 0; i < 12; i++) { z = float2(z.x * z.x - z.y * z.y, 2 * z.x * z.y) + t; if (dot(z, z) > 4) break; n += 1; } return float4(z * k.xy, n / 12, 1); }'),
 ('texture kinds', 'ps_2_0', 'sampler2D a : register(s0); samplerCUBE b : register(s1); sampler3D d : register(s2); float4 main(float4 t : TEXCOORD0, float3 u : TEXCOORD1) : COLOR { return tex2Dproj(a, t) + texCUBE(b, u) * tex3D(d, u.yzx) + tex2Dbias(a, float4(t.xy, 0, -1)); }'),
 ('derivatives', 'ps_2_a', 'sampler2D a : register(s0); float4 main(float2 t : TEXCOORD0) : COLOR { return tex2Dgrad(a, t, ddx(t), ddy(t) * 2) + fwidth(t.x); }'),
 ('clip and face', 'ps_3_0', 'float4 k : register(c0); float4 main(float4 t : TEXCOORD0, float f : VFACE) : COLOR { clip(t.w - k.x); return f > 0 ? t : t.wzyx * k; }'),
 ('functions', 'ps_2_a', 'float4 k : register(c0); float wave(float x) { return sin(x) * cos(x * 0.5); } half3 mix3(half3 a, half3 b) { return a * b + reflect(a, normalize(b)); } float4 main(float4 t : TEXCOORD0, float4 u : COLOR0) : COLOR { float3 m = mix3(t.xyz, u.xyz); return float4(cross(m, k.xyz), wave(t.w)) + smoothstep(0, 1, t) + exp2(u.x) + log2(abs(t.y) + 1) + fmod(t.z, 0.7) + atan2(t.x, u.y) + acos(u.z) + step(k, t) + sign(t) * floor(u) + sqrt(abs(t)); }'),
 ('whole numbers', 'vs_3_0', 'int4 n : register(c5); float4 v[4] : register(c8); void main(float4 p : POSITION, int4 b : BLENDINDICES, out float4 o : POSITION, out float4 c : TEXCOORD3) { int k = b.x % 4; o = p + v[k]; c = v[3 - k] * (b.y / 2) + (n.x > b.z ? 1 : 0); }'),
 ('old pixel shader', 'ps_1_1', 'sampler s : register(s0); float4 k : register(c0); float4 main(float4 c : COLOR0, float2 t : TEXCOORD0) : COLOR { return tex2D(s, t) * c * k; }'),
 ('no pixel shader inputs', 'ps_2_0', 'float4 main() : COLOR0 { return float4(1, 0.5, 0.25, 1); }'),
]


def own_program(start):
    """The text in the game's memory image that begins like this."""
    d = open(sys.argv[2], 'rb').read()
    i = d.index(start)
    return d[i:d.index(b'\0', i)].decode()


# ---------------------------------------------------------------- the port in the emulator
def shader_fields():
    """Offsets in the runtime's Shader structure, from its declaration."""
    text = re.sub(r'//.*', '', open(os.path.dirname(os.path.abspath(__file__)) + '/../runtime/shader.h').read())
    body = re.search(r'typedef struct \{([^{}]*)\} Shader;', text)[1]
    at, out = 0, {}
    for t, names in re.findall(r'(int|uint32_t|uint8_t|char)\s+([^;]+);', body):
        for n in names.split(','):
            name, count = re.match(r'\s*\*?(\w+)(?:\[(\d+)\])?', n).groups()
            size = 8 if '*' in n else 4 if t in ('int', 'uint32_t') else 1
            at = at + size - 1 & -size
            out[name] = at
            at += size * int(count or 1)
    return out


class Port(Arm):
    def __init__(self, elf, image):
        self.files = Files()
        super().__init__(elf, image)
        self.call('rt_init', G, SIZE, IMAGE_SIZE)
        self.cpu, self.addr = self.call('rt_prepare'), {}

    def svc(self, uc, n, u):
        k = uc.reg_read(X[8])
        if n == 2 and 20 <= k <= 32:
            try:
                r = self.files.call(uc, k, *(uc.reg_read(X[i]) for i in range(4)))
            except (OSError, KeyError):
                r = -1
            uc.reg_write(X[0], r & (1 << 64) - 1)
        elif n == 2 and k == 3:
            uc.reg_write(X[0], time.perf_counter_ns())
        else:
            super().svc(uc, n, u)

    def guest(self, fn, *args):
        self.uc.mem_write(G + 0x2f0000, struct.pack('<%dI' % (1 + len(args)), 0, *args))
        self.uc.mem_write(self.cpu + 16, struct.pack('<I', 0x2f0000))
        self.code = None
        self.call('rt_call', self.cpu, fn)
        assert self.code is None, self.log[-3:]
        eax, esp = struct.unpack('<I12xI', self.uc.mem_read(self.cpu, 20))
        assert esp == 0x2f0004 + 4 * len(args), 'stack not cleaned'
        return eax

    def word(self, a):
        return struct.unpack('<I', self.uc.mem_read(G + a, 4))[0]

    def method(self, obj, k, *args):
        return self.guest(self.word(self.word(obj) + 4 * k), obj, *args)

    def take(self, obj):                            # contents of an ID3DXBuffer, then release it
        data = bytes(self.uc.mem_read(G + self.method(obj, 3), self.method(obj, 4)))
        assert self.method(obj, 1) == 2 and self.method(obj, 2) == 1 and self.method(obj, 2) == 0
        return data

    def compile(self, src, profile, macros=()):
        if not self.addr:
            self.uc.mem_write(STACK, b'D3DXCompileShader\0')
            self.addr = self.call('rt_native', STACK)
        at, ptr = BUF + 0x100, []
        for s in (src, 'main', profile, *[x for m in macros for x in m]):
            self.uc.mem_write(G + at, s.encode() + b'\0')
            ptr.append(at)
            at += len(s) + 16 & ~15
        self.uc.mem_write(G + at, struct.pack('<%dI' % (len(ptr) - 1), *ptr[3:], 0, 0))
        r = self.guest(self.addr, ptr[0], len(src), at if macros else 0, 0, ptr[1], ptr[2], 0, BUF, BUF + 4, 0)
        code, err = self.word(BUF), self.word(BUF + 4)
        return r, code and self.take(code), err and self.take(err).decode()

    def glsl(self, code):
        """GLSL text of bytecode through the runtime's own translator (shader.c)."""
        at = STACK + 0x100000
        self.uc.mem_write(at, code)
        self.uc.mem_write(STACK, bytes(4096))
        self.call('sh_translate', at, len(code) // 4, 0, STACK)
        at = shader_fields()
        field = lambda n: struct.unpack('<I', self.uc.mem_read(STACK + at[n], 4))[0]
        if not field('ok'):
            return None, bytes(self.uc.mem_read(STACK + at['error'], 96)).split(b'\0')[0].decode()
        assert field('tokens') == len(code) // 4, 'length'
        # the last argument chooses a variant (no alpha test, no fog); see V_ALPHA in shader.h
        p, s = self.call('sh_source', STACK, 0 if field('pixel') else field('outputs'), 8), b''
        while b'\0' not in s:
            s += bytes(self.uc.mem_read(p + len(s), 1024))
        return s.split(b'\0')[0], ''


# ---------------------------------------------------------------- Microsoft's compiler
def reference(src, profile, macros=()):
    dll = C.WinDLL('C:/Windows/System32/d3dcompiler_47.dll')
    code, err = C.c_void_p(), C.c_void_p()
    defs = (C.c_char_p * (2 * len(macros) + 2))(*[x.encode() for m in macros for x in m], None, None)
    r = dll.D3DCompile(src.encode(), C.c_size_t(len(src)), None, defs, None, b'main', profile.encode(), 0x1000, 0, C.byref(code), C.byref(err))

    def blob(p):
        vt = C.cast(C.cast(p, C.POINTER(C.c_void_p))[0], C.POINTER(C.c_void_p))
        at = C.WINFUNCTYPE(C.c_void_p, C.c_void_p)(vt[3])(p)
        return C.string_at(at, C.WINFUNCTYPE(C.c_size_t, C.c_void_p)(vt[4])(p))
    return blob(code) if r >= 0 else None, blob(err).decode().strip('\0') if err else ''


# ---------------------------------------------------------------- bytecode interpreter
OPS = {0: 'nop', 1: 'mov', 2: 'add', 3: 'sub', 4: 'mad', 5: 'mul', 6: 'rcp', 7: 'rsq', 8: 'dp3', 9: 'dp4', 10: 'min', 11: 'max', 12: 'slt', 13: 'sge', 14: 'exp', 15: 'log', 16: 'lit', 17: 'dst',
       18: 'lrp', 19: 'frc', 20: 'm4x4', 21: 'm4x3', 22: 'm3x4', 23: 'm3x3', 24: 'm3x2', 27: 'loop', 29: 'endloop', 31: 'dcl', 32: 'pow', 33: 'crs', 34: 'sgn', 35: 'abs', 36: 'nrm', 37: 'sincos', 38: 'rep',
       39: 'endrep', 40: 'if', 41: 'ifc', 42: 'else', 43: 'endif', 44: 'break', 45: 'breakc', 46: 'mova', 47: 'defb', 48: 'defi', 65: 'texkill', 66: 'tex', 78: 'expp', 79: 'logp', 81: 'def', 88: 'cmp',
       90: 'dp2add', 91: 'dsx', 92: 'dsy', 93: 'texldd', 94: 'setp', 95: 'texldl', 96: 'breakp'}
TYPES = {0: 'r', 1: 'v', 2: 'c', 3: 'a', 4: 'oPos', 5: 'oD', 6: 'o', 7: 'i', 8: 'oC', 9: 'oDepth', 10: 's', 14: 'b', 15: 'aL', 17: 'vMisc', 19: 'p'}


class Code:
    def __init__(self, data):
        w = struct.unpack('<%dI' % (len(data) // 4), data)
        self.pixel, self.major, self.minor = w[0] >> 16 == 0xffff, w[0] >> 8 & 255, w[0] & 255
        self.ins, self.table, k = [], {}, 1
        while w[k] != 0xffff:
            op = w[k] & 0xffff
            if op == 0xfffe:
                n = w[k] >> 16 & 0x7fff
                if w[k + 1] == 0x42415443:
                    self.ctab(data[4 * k + 8:4 * (k + 1 + n)])
                k += 1 + n
                continue
            if self.major >= 2:
                n = w[k] >> 24 & 15
            else:
                n = 5 if op == 81 else next(j for j in range(9) if not w[k + 1 + j] >> 31)
            self.ins.append((OPS.get(op, op), w[k], w[k + 1:k + 1 + n]))
            k += 1 + n
        assert k + 1 == len(w), 'words after the end'

    def ctab(self, d):
        n, at = struct.unpack_from('<2I', d, 12)
        for k in range(n):
            name, where, index, count = struct.unpack_from('<IHHH', d, at + 20 * k)
            self.table[d[name:d.index(b'\0', name)].decode()] = ('bics'[where], index, count)

    @staticmethod
    def reg(t):
        return TYPES.get(t >> 28 & 7 | t >> 8 & 0x18, '?'), t & 0x7ff

    def text(self):
        out = ['%ss_%d_%d %s' % ('vp'[self.pixel], self.major, self.minor, self.table)]
        for n, w, p in self.ins:
            if n in ('def', 'defi', 'defb'):
                out.append('  %s %s%d %s' % ((n,) + self.reg(p[0]) + (struct.unpack('<4f', struct.pack('<4I', *p[1:])) if n == 'def' else p[1:],)))
            else:
                out.append('  %s %s' % (n, ' '.join('%s%d%s' % (*self.reg(t), '.%x' % (t >> 16 & 0xfff)) for t in p)))
        return '\n'.join(out)

    def run(self, seed):
        """Execute once with constants and inputs that depend only on names and the seed. Returns {(semantic, component): value}."""
        rnd = lambda *k: random.Random(repr((seed,) + k))
        R, dcl, kinds, out, steps = {}, {}, {}, {}, 0
        for name, (kind, index, count) in self.table.items():
            for k in range(count):
                r = rnd(name.strip('$'), k)
                if kind == 'c':
                    whole = name == 'n'
                    R['c', index + k] = [r.randint(0, 3) if whole else r.uniform(-1.5, 1.5) for _ in range(4)]
                elif kind == 'i':
                    R['i', index + k] = [r.randint(1, 4), 0, 1, 0]
                elif kind == 'b':
                    R['b', index + k] = r.random() < .5
        for n, w, p in self.ins:
            if n == 'def':
                R['c', self.reg(p[0])[1]] = list(struct.unpack('<4f', struct.pack('<4I', *p[1:])))
            elif n == 'defi':
                R['i', self.reg(p[0])[1]] = list(struct.unpack('<4i', struct.pack('<4I', *p[1:])))
            elif n == 'defb':
                R['b', self.reg(p[0])[1]] = p[1] != 0
            elif n == 'dcl':
                kind, k = self.reg(p[1])
                usage, index = p[0] & 31, p[0] >> 16 & 15
                if kind == 's':
                    kinds[k] = p[0] >> 27 & 15
                elif kind == 'o':
                    for c in range(4):
                        if p[1] >> 16 + c & 1:
                            dcl[k, c] = (usage, index, c)
                elif kind == 'vMisc':
                    R[kind, k] = [rnd('misc', k).choice((-1., 1.))] * 4 if k else [10., 20., 0., 0.]
                else:
                    if self.pixel and self.major < 3:
                        usage, index = (5, k) if kind == 'a' else (10, k)
                    r = rnd('in', usage, index)
                    v = [float(r.randint(0, 3)) if usage == 2 else r.uniform(-1.2, 1.2) for _ in range(4)]
                    if self.pixel and self.major < 3 and usage == 10:
                        v = [abs(x) / 1.2 for x in v]               # colours arrive clamped, and Microsoft's compiler relies on it
                    if usage in (0, 9):
                        v[3] = 1.
                    old = R.setdefault((kind, k), [None] * 4)       # several semantics can share a register
                    for c in range(4):
                        if p[1] >> 16 + c & 1:
                            old[c] = v[c]

        def index(t, rel):
            kind, k = self.reg(t)
            if t >> 13 & 1:
                if rel is None:
                    k += int(R['a', 0][0])
                else:
                    k += int(R['aL', 0][0] if self.reg(rel)[0] == 'aL' else R['a', 0][rel >> 16 & 3])
            return kind, k

        def fetch(p, k):
            t = p[k]
            rel = None
            k += 1
            if t >> 13 & 1 and self.major >= 2:
                rel, k = p[k], k + 1
            key = index(t, rel)
            if key[0] == 's':
                return key[1], k, t
            v = R[key]                                              # a KeyError means that something undefined is read
            if key[0] == 'b':
                return v != (t >> 24 & 15 == 13), k, t
            z, m = t >> 16 & 255, t >> 24 & 15
            v = [v[z >> 2 * c & 3] for c in range(4)]
            f = {0: lambda x: x, 1: lambda x: -x, 11: abs, 12: lambda x: -abs(x), 13: lambda x: not x}[m]
            return [None if x is None else f(x) for x in v], k, t

        def texture(unit, v, mode, extra=()):
            n = 2 if kinds[unit] == 2 else 3
            q = [x / v[3] for x in v[:n]] if mode == 1 else v[:n]
            s = unit + (v[3] * .1 if mode in (2, 3) else 0) + sum(sum(e[:n]) for e in extra) * .1
            return [.5 + .5 * math.sin(s + c + sum((1.3 + j + c) * x for j, x in enumerate(q))) for c in range(4)]
        CMPS = [None, lambda a, b: a > b, lambda a, b: a == b, lambda a, b: a >= b, lambda a, b: a < b, lambda a, b: a != b, lambda a, b: a <= b]
        at, loops = 0, []

        def skip(at, stop, opens=('if', 'ifc', 'loop', 'rep'), ends=('endif', 'endloop', 'endrep')):       # to the matching end of a block
            depth = 0
            while True:
                n = self.ins[at][0]
                if not depth and n in stop:
                    return at
                depth += n in opens
                depth -= n in ends
                at += 1
        while at < len(self.ins):
            n, w, p = self.ins[at]
            at += 1
            steps += 1
            assert steps < 20000, 'endless loop'
            if n in ('def', 'defi', 'defb', 'dcl', 'nop'):
                continue
            if n in ('loop', 'rep'):
                v = fetch(p, 1 if n == 'loop' else 0)[0]
                loops.append([at, v[0], v[2], R.get(('aL', 0))])
                if n == 'loop':
                    R['aL', 0] = [v[1]] * 4
                if v[0] <= 0:
                    at = skip(at, ('endloop', 'endrep'))
                    loops[-1][1] = 1
                continue
            if n in ('endloop', 'endrep'):
                l = loops[-1]
                l[1] -= 1
                if n == 'endloop':
                    R['aL', 0] = [R['aL', 0][0] + l[2]] * 4
                if l[1] > 0:
                    at = l[0]
                else:
                    loops.pop()
                    if n == 'endloop':
                        R['aL', 0] = l[3]
                continue
            if n in ('if', 'ifc'):
                a, k, t = fetch(p, 0)
                yes = CMPS[w >> 16 & 7](a[0], fetch(p, k)[0][0]) if n == 'ifc' else a if self.reg(t)[0] == 'b' else a[0]
                if not yes:
                    at = skip(at, ('else', 'endif')) + 1
                continue
            if n == 'else':
                at = skip(at, ('endif',)) + 1
                continue
            if n == 'endif':
                continue
            if n in ('break', 'breakc', 'breakp'):
                if n == 'break' or (CMPS[w >> 16 & 7](fetch(p, 0)[0][0], fetch(p, 1)[0][0]) if n == 'breakc' else fetch(p, 0)[0][0]):
                    at = skip(at, ('endloop', 'endrep'), ('loop', 'rep'), ('endloop', 'endrep')) + 1
                    l = loops.pop()
                    R['aL', 0] = l[3]
                continue
            d, k = p[0], 1
            if n == 'texkill':
                v = R[self.reg(d)]
                if any(x < 0 for x in v[:4 if self.major > 1 else 3]):      # whole register, whatever the mask says
                    return {'killed': 1.}
                continue
            rel = None
            if d >> 13 & 1 and self.major >= 2:
                rel, k = p[1], 2
            pred = None
            if w >> 28 & 1 and self.major >= 2:
                pred, k, _ = fetch(p, k)
            v, toks = [], []
            while k < len(p):
                x, k, t = fetch(p, k)
                v.append(x)
                toks.append(t)
            kind, num = index(d, rel)
            mask = [c for c in range(4) if d >> 16 + c & 1] if kind != 'oDepth' else [0]
            a, b, c3 = (v + [None] * 3)[:3]
            dot = lambda a, b, n: sum(a[k] * b[k] for k in range(n))
            each = lambda f: [f(c) if c in mask else None for c in range(4)]
            if n in ('m4x4', 'm4x3', 'm3x4', 'm3x3', 'm3x2'):
                rows = [R[self.reg(toks[1])[0], self.reg(toks[1])[1] + k] for k in range(int(n[3]))]
                r = [dot(a, x, int(n[1])) for x in rows] + [0.] * 4
            elif n in ('dp3', 'dp4'):
                r = [dot(a, b, int(n[2]))] * 4
            elif n == 'dp2add':
                r = [dot(a, b, 2) + c3[0]] * 4
            elif n == 'crs':
                r = [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], None]
            elif n == 'nrm':
                s = dot(a, a, 3)
                r = each(lambda c: a[c] / math.sqrt(s) if s else 0.)
            elif n in ('rcp', 'rsq', 'exp', 'log', 'pow', 'sincos', 'logp') or (n == 'expp' and self.major >= 2):
                s = a[3]
                r = {'rcp': lambda: 1 / s if s else 3.4e38, 'rsq': lambda: 1 / math.sqrt(abs(s)) if s else 3.4e38, 'exp': lambda: 2. ** min(s, 120.), 'expp': lambda: 2. ** min(s, 120.), 'log': lambda: math.log2(abs(s)) if s else -3.4e38,
                     'logp': lambda: math.log2(abs(s)) if s else -3.4e38, 'pow': lambda: abs(s) ** b[3] if s or b[3] > 0 else 1., 'sincos': lambda: None}[n]()
                r = [math.cos(s), math.sin(s), 0., 0.] if n == 'sincos' else [r] * 4
            elif n == 'expp':
                r = [2. ** math.floor(a[3]), a[3] - math.floor(a[3]), 2. ** a[3], 1.]
            elif n == 'lit':
                r = [1., max(a[0], 0.), max(a[1], 0.) ** a[3] if a[0] > 0 and a[1] > 0 else 0., 1.]
            elif n == 'dst':
                r = [1., a[1] * b[1], a[2], b[3]]
            elif n in ('tex', 'texldl', 'texldd'):
                r = texture(b, a, {'tex': w >> 16 & 3, 'texldl': 3, 'texldd': 4}[n], v[2:])
                z = toks[1] >> 16 & 255
                r = [r[z >> 2 * c & 3] for c in range(4)]
            else:
                r = each({'mov': lambda c: a[c], 'mova': lambda c: math.floor(a[c] + .5), 'add': lambda c: a[c] + b[c], 'sub': lambda c: a[c] - b[c], 'mul': lambda c: a[c] * b[c], 'mad': lambda c: a[c] * b[c] + c3[c],
                          'min': lambda c: min(a[c], b[c]), 'max': lambda c: max(a[c], b[c]), 'slt': lambda c: float(a[c] < b[c]), 'sge': lambda c: float(a[c] >= b[c]), 'lrp': lambda c: a[c] * (b[c] - c3[c]) + c3[c],
                          'frc': lambda c: a[c] - math.floor(a[c]), 'sgn': lambda c: float((a[c] > 0) - (a[c] < 0)), 'abs': lambda c: abs(a[c]), 'cmp': lambda c: b[c] if a[c] >= 0 else c3[c],
                          'dsx': lambda c: a[c] * .5, 'dsy': lambda c: a[c] * .25, 'setp': lambda c: CMPS[w >> 16 & 7](a[c], b[c])}[n])
            if d >> 20 & 1:
                r = [x if x is None else min(max(x, 0.), 1.) for x in r]
            if kind == 'a' and n == 'mov':
                r = [x if x is None else math.floor(x) for x in r]
            old = R.setdefault((kind, num), [None] * 4)
            for c in mask:
                if pred is None or pred[c]:
                    old[c] = r[c]
        for (kind, num), v in R.items():
            for c, x in enumerate(v) if kind in ('oPos', 'oD', 'o', 'oC', 'oDepth') else ():
                if x is not None:
                    if kind == 'o' and self.major == 3:
                        key = dcl.get((num, c), ('undeclared', num, c))
                    else:
                        key = {'oPos': ((0, 0, c), (11, 0, 0), (4, 0, 0))[num], 'oD': (10, num, c), 'o': (5, num, c), 'oC': ('oC', num, c), 'oDepth': ('oDepth',)}[kind]
                    if key[0] in (4, 11):
                        key = (key[0], key[1], 0)                   # one number, whatever component carries it
                    out[key] = x
        return out


# ---------------------------------------------------------------- OpenGL driver of this PC
class Driver:
    def __init__(self):
        import gl
        self.g = gl.GL(None)

    def compile(self, text, pixel):
        g = self.g.get
        s = g('glCreateShader', 'ii')(0x8B30 if pixel else 0x8B31)
        t = C.create_string_buffer(text)
        g('glShaderSource', 'viiPp')(s, 1, C.addressof((C.c_void_p * 1)(C.addressof(t))), None)
        g('glCompileShader', 'vi')(s)
        ok, log = C.c_int(), C.create_string_buffer(2000)
        g('glGetShaderiv', 'viip')(s, 0x8B81, C.addressof(ok))
        g('glGetShaderInfoLog', 'viipp')(s, 2000, None, log)
        g('glDeleteShader', 'vi')(s)
        return ok.value, log.value.decode()


def compare(mine, ref):
    """None when both programs do the same, else what differs."""
    for name in mine.table.keys() & ref.table.keys():
        if mine.table[name][:2] != ref.table[name][:2] and mine.table[name][0] != ref.table[name][0]:
            return 'register set of %s: %s, reference %s' % (name, mine.table[name], ref.table[name])
    for seed in range(40):
        a, b = mine.run(seed), ref.run(seed)
        if a.keys() != b.keys():
            return 'outputs written: only port %s, only reference %s' % (sorted(map(str, a.keys() - b.keys())), sorted(map(str, b.keys() - a.keys())))
        for k in a:
            if abs(a[k] - b[k]) > 2e-3 * max(1, abs(b[k])):
                return 'seed %d, output %s: %g, reference %g' % (seed, k, a[k], b[k])


# ---------------------------------------------------------------- the game's own shader fragments, read from the installed packages
def unpack(d):
    """RefPack."""
    i = 2 + (4 if d[0] & 0x80 else 3) * (1 + (d[0] & 1))
    o = bytearray()
    while i < len(d):
        c = d[i]
        n = off = 0
        if c < 0x80:
            p, n, off, i = c & 3, (c >> 2 & 7) + 3, ((c & 0x60) << 3) + d[i + 1] + 1, i + 2
        elif c < 0xc0:
            p, n, off, i = d[i + 1] >> 6, (c & 63) + 4, ((d[i + 1] & 63) << 8) + d[i + 2] + 1, i + 3
        elif c < 0xe0:
            p, n, off, i = c & 3, ((c & 12) << 6) + d[i + 3] + 5, ((c & 16) << 12) + (d[i + 1] << 8) + d[i + 2] + 1, i + 4
        elif c < 0xfc:
            p, i = ((c & 31) << 2) + 4, i + 1
        else:
            o += d[i + 1:i + 1 + (c & 3)]
            break
        o += d[i:i + p]
        i += p
        for _ in range(n):
            o.append(o[-off])
    return bytes(o)


def resources(path, group):
    f = open(path, 'rb')
    h = f.read(96)
    n, size, at = (struct.unpack_from('<I', h, k)[0] for k in (36, 44, 64))
    f.seek(at)
    x = f.read(size)
    flags, p, same = x[0], 4, [None] * 3
    for k in range(3):
        if flags >> k & 1:
            same[k], p = struct.unpack_from('<I', x, p)[0], p + 4
    for _ in range(n):
        key = []
        for k in range(3):
            if same[k] is None:
                key.append(struct.unpack_from('<I', x, p)[0])
                p += 4
            else:
                key.append(same[k])
        _, at, packed, _, how = struct.unpack_from('<4IH', x, p)
        p += 20
        if key[1] == group:
            f.seek(at)
            d = f.read(packed & 0x7fffffff)
            yield unpack(d) if how == 0xffff else d


def fragments(d):
    """Yields (is pixel code, name, code, helpers, [(declaration, registers)])."""
    def string(p):
        n = struct.unpack_from('>I', d, p)[0]
        t = d[p + 4:p + 4 + n]
        if n > 60000 or len(t) < n or any(c > 126 or c < 32 and c not in (9, 10, 13) for c in t):
            raise ValueError
        return t.decode(), p + 4 + n
    p = 0
    while (p := d.find(b'\0\0\0\3', p)) >= 0:                      # no index: try every place that looks like the start of one
        try:
            code, q = string(p + 4)
            helpers, q = string(q)
            uniforms = []
            for _ in range(struct.unpack_from('>I', d, q)[0]):
                u, q = string(q + 4 if not uniforms else q)
                if not re.fullmatch(r'\w+ \w+(\[\d+\])?', u):
                    raise ValueError
                uniforms.append((u, struct.unpack_from('>H', d, q + 4)[0]))
                q += 12
            q += 0 if uniforms else 4
            pixel = d[q:q + 8] == b'\xff' * 8
            if pixel:
                q += 8
                while not d[q]:
                    q += 1
                q -= 3
            name, q = string(q)
            if not re.fullmatch(r'\w+', name):
                raise ValueError
            yield pixel, name, code, helpers, uniforms
            p = q
        except (ValueError, struct.error, IndexError):
            p += 1


def program(f, wide=4):
    """A whole program around one fragment, laid out as the game's shader builder does it."""
    pixel, _, code, helpers, uniforms = f
    code, helpers = (re.sub(r'<[ts](\d)>', r'\1', t) for t in (code, helpers))
    top, at = '', 0
    for u, n in uniforms:
        top, at = top + 'extern uniform %s : register(c%d);\n' % (u, at), at + n
    for k in range(8):
        if re.search(r'\bSampler%d\b' % k, code + helpers) and 'sampler Sampler%d' % k not in helpers:
            top += 'extern uniform sampler Sampler%d : register(s%d);\n' % (k, k)
    tex = [('float%d' % wide, 'texcoord%d' % k, 'TEXCOORD%d' % k) for k in range(8)]
    struct_ = lambda name, m, sem=True: 'struct %s\n{\n%s};\n' % (name, ''.join('%s %s%s;\n' % (t, n, ' : ' + x if sem else '') for t, n, x in m))
    if pixel:
        out = [('float4', 'color', 'COLOR0')] + [x for x in (('float4', 'color1', 'COLOR1'), ('float', 'depth', 'DEPTH')) if 'Current.' + x[1] in code]
        return (top + helpers + struct_('cFragIn', [('float4', 'color', 'COLOR0')] + tex) + struct_('cFragCurrent', out, False) + struct_('cFragOut', out)
                + 'cFragOut main( cFragIn In )\n{\ncFragCurrent Current;\ncFragOut Out;\nCurrent.color = In.color;\n' + code + ''.join('\nOut.%s = Current.%s;' % (n, n) for _, n, _ in out) + '\nreturn Out;\n}\n')
    first = [('float4', 'position', 'POSITION0'), ('float4', 'normal', 'NORMAL0'), ('int4', 'indices', 'BLENDINDICES0'), ('float4', 'weights', 'BLENDWEIGHT0'), ('float4', 'tangent', 'TANGENT0'),
             ('float4', 'binormal', 'BINORMAL0'), ('float4', 'color', 'COLOR0'), ('float4', 'color1', 'COLOR1')]
    if 'nonUniformScale' in helpers and 'bool nonUniformScale' not in helpers:
        top = 'static const bool nonUniformScale = (true);\n' + top
    return (top + helpers + struct_('cVertIn', first + tex) + struct_('cVertCurrent', first + tex, False) + struct_('cVertOut', tex + [('float4', 'diffuse', 'COLOR0'), ('float4', 'position', 'POSITION')])
            + 'cVertOut main( cVertIn In )\n{\ncVertCurrent Current;\ncVertOut Out;\n' + ''.join('Current.%s = In.%s;\n' % (n, n) for _, n, _ in first + tex) + ''.join('Out.%s = 0;\n' % n for _, n, _ in tex) + code
            + ''.join('Out.%s += Current.%s;\n' % (n, n) for _, n, _ in tex if 'Out.texcoord' not in code) + 'Out.diffuse = Current.color;\nOut.position = Current.position;\nreturn Out;\n}\n')


# Microsoft's compiler loses the floor() in this one; the port's result agrees with the formula worked out by hand.
REFERENCE_WRONG = ('textureBombPixelBuilder',)


def game_tests(want):
    """Programs made from the game's fragments. A name missing in one is usually set by an earlier fragment, which is then put in front."""
    seen = {}
    for p in ('Data/Spore_Graphics.package', 'DataEP1/Spore_EP1_Data.package', 'Data/PatchData.package'):
        for d in resources(GAME + '/' + p, 0x40212002):
            for f in fragments(d):
                seen.setdefault((f[0], f[2], f[3]), f)
    skipped = 0
    for f in seen.values():
        if want not in f[1] or f[1] in REFERENCE_WRONG:
            continue
        profile, g, used = 'ps_3_0' if f[0] else 'vs_3_0', f, {f[1]}
        for _ in range(8):
            code, err = reference(program(g), profile)
            m = re.search(r"X3004: undeclared identifier '(\w+)'", err)
            if code or not m:
                break
            found = [x for x in seen.values() if x[0] == f[0] and x[1] not in used and re.search(r'\b(float|half|int)\d?(x\d)? +%s\b' % m[1], x[2] + x[3] + ' '.join(u for u, _ in x[4]))]
            if not found:
                break
            x = min(found, key=lambda x: len(x[2]) + len(x[3]))
            used.add(x[1])
            g = (f[0], f[1], x[2] + g[2], x[3] + ('' if g[3] in x[3] else g[3]), g[4] + [u for u in x[4] if u not in g[4]])
        wide = next((w for w in (4, 3, 2, 1) if reference(program(g, w), profile)[0]), 0)
        if wide:
            yield f[1], profile, program(g, wide)
        else:
            skipped += 1                            # needs surroundings that this test does not know
    print('%d different fragments, %d left out because even the reference cannot compile them alone' % (len(seen), skipped))


def main():
    t0, bad = time.time(), 0
    want = sys.argv[3] if len(sys.argv) > 3 else ''
    port = Port(sys.argv[1], sys.argv[2])
    for f in glob.glob(USER + '/ShaderCache/*.bin'):
        os.remove(f)
    try:
        driver = Driver()
    except (OSError, AttributeError) as e:
        driver = None
        print('no OpenGL driver to test with:', e)
    game = want == 'fragments'
    if game:
        want = sys.argv[4] if len(sys.argv) > 4 else ''
    for name, profile, src in game_tests(want) if game else TESTS:
        if not game and want not in name:
            continue
        if isinstance(src, bytes):
            src = own_program(src)
        r, code, err = port.compile(src, profile)
        refcode, referr = reference(src, profile)
        why, note = None, ''
        if not refcode:
            note = 'reference refuses: ' + referr.split('\n')[0]
        if r:
            why = 'refused: ' + err.strip().split('\n')[0] if refcode else None
            note += '; port too'
        else:
            mine = Code(code)
            if 'SHOW' in os.environ:
                print(mine.text(), '\n-- reference', Code(refcode).text() if refcode else '')
            glsl, e = port.glsl(code)
            if not glsl:
                why = 'not translated to GLSL: ' + e
            elif driver:
                ok, log = driver.compile(glsl, mine.pixel)
                why = None if ok else 'OpenGL: ' + log
            if refcode and not why:
                try:
                    why = compare(mine, Code(refcode))
                except (KeyError, TypeError) as e:
                    why = 'reads something undefined: %r' % e
            note += '%d instructions, reference %s' % (sum(x[0] not in ('dcl', 'def', 'defi') for x in mine.ins), sum(x[0] not in ('dcl', 'def', 'defi') for x in Code(refcode).ins) if refcode else '-')
        ms = re.search(r'in (\d+) ms', port.log[-1])
        print('%-4s %-7s %-32s %s%s' % ('BAD' if why else 'ok', profile, name, why or note, ', %s ms in the emulator' % ms[1] if ms else ''))
        bad += bool(why)

    def check(what, ok):
        nonlocal bad
        print('%-4s %s' % ('ok' if ok else 'BAD', what))
        bad += not ok
    if not want and not game:
        name, profile, src = TESTS[4]
        n = len(port.log)
        first = port.compile(src, profile)
        check('second request comes from the cache', first[0] == 0 and len(port.log) == n)
        for f in glob.glob(USER + '/ShaderCache/*.bin'):
            open(f, 'r+b').truncate(os.path.getsize(f) - 3)
        check('damaged cache files are replaced', port.compile(src, profile) == first and len(port.log) == n + 1 and port.compile(src, profile) == first and len(port.log) == n + 1)
        m = 'float4 main(float4 t : TEXCOORD0) : COLOR { return t * SCALE; }'
        a, b = [port.compile(m, 'ps_2_0', (('SCALE', s),)) for s in ('2', '3')]
        check('macros', a[0] == b[0] == 0 and a[1] != b[1] and not compare(Code(a[1]), Code(reference(m, 'ps_2_0', (('SCALE', '2'),))[0])))
        r, code, err = port.compile('float4 main() : COLOR { return undefined_name; }', 'ps_2_0')
        check('an error is reported: ' + str(err).strip(), r == 0x80004005 and not code and 'undefined_name' in err)
        r, code, err = port.compile('float4 main( : COLOR { return 1; }', 'ps_2_0')
        check('a syntax error is reported: ' + str(err).strip(), r == 0x80004005 and not code and 'syntax error' in err)
        r, code, err = port.compile('#include "x.fxh"\nfloat4 main() : COLOR { return 1; }', 'ps_2_0')
        check('#include fails without a handler', r == 0x80004005)
        port.uc.mem_write(STACK + 0x17ff000, b'\xa5' * 0x800000)
        port.compile(TESTS[5][2] + ' ', TESTS[5][1])
        used = len(bytes(port.uc.mem_read(STACK + 0x17ff000, 0x800000)).lstrip(b'\xa5'))
        check('native stack used: %d KB' % (used >> 10), used < 900 << 10)
    print('%d problems, %.0f s' % (bad, time.time() - t0))
    return bad > 0


if __name__ == '__main__':
    sys.exit(main())
