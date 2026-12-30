"""Sample the busiest thread's position in a running PC build. pcprof.py EXE SECONDS WAIT (starts the program itself, hidden)"""
import ctypes as C, ctypes.wintypes as W, subprocess, sys, time, os, bisect, collections
k = C.WinDLL('kernel32'); p = C.WinDLL('psapi')
for n, r, a in (('OpenThread', W.HANDLE, [W.DWORD, W.BOOL, W.DWORD]), ('SuspendThread', W.DWORD, [W.HANDLE]), ('ResumeThread', W.DWORD, [W.HANDLE]), ('GetThreadContext', W.BOOL, [W.HANDLE, C.c_void_p]), ('CreateToolhelp32Snapshot', W.HANDLE, [W.DWORD, W.DWORD]), ('Thread32First', W.BOOL, [W.HANDLE, C.c_void_p]), ('Thread32Next', W.BOOL, [W.HANDLE, C.c_void_p]), ('CloseHandle', W.BOOL, [W.HANDLE]), ('OpenProcess', W.HANDLE, [W.DWORD, W.BOOL, W.DWORD]), ('GetThreadTimes', W.BOOL, [W.HANDLE] + [C.c_void_p] * 4)):
    f = getattr(k, n); f.restype = r; f.argtypes = a
p.EnumProcessModules.argtypes = [W.HANDLE, C.c_void_p, W.DWORD, C.c_void_p]
exe, secs, wait = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
syms = sorted((int(l.split()[0], 16), l.split()[2]) for l in open(exe[:-4] + '.sym') if len(l.split()) == 3); at = [s[0] for s in syms]
q = subprocess.Popen([exe], stdout=open('build/prof_log.txt', 'w'), stderr=subprocess.STDOUT); time.sleep(wait)
h = k.OpenProcess(0x410, 0, q.pid); m = C.c_void_p(); p.EnumProcessModules(h, C.byref(m), 8, C.byref(W.DWORD())); base = m.value
s = k.CreateToolhelp32Snapshot(4, 0); e = (W.DWORD * 7)(28); T = []
ok = k.Thread32First(s, e)
while ok:
    if e[3] == q.pid: T.append(k.OpenThread(0x4a, 0, e[2]))
    ok = k.Thread32Next(s, e)
def cpu(t):
    v = [C.c_uint64() for _ in range(4)]; k.GetThreadTimes(t, *map(C.byref, v)); return v[2].value + v[3].value
raw = C.create_string_buffer(1232 + 16); ctx = (C.addressof(raw) + 15) & ~15
hits = collections.defaultdict(collections.Counter); c0 = {t: cpu(t) for t in T}; last = dict(c0); end = time.time() + secs
while time.time() < end:
    for t in T:
        if k.SuspendThread(t) == 0xffffffff: continue
        C.c_uint32.from_address(ctx + 48).value = 0x100001
        if k.GetThreadContext(t, ctx):
            ip = C.c_uint64.from_address(ctx + 248).value - base + 0x140000000
            i = bisect.bisect_right(at, ip) - 1
            hits[t][syms[i][1] if 0 <= ip - 0x140000000 < 1 << 30 and i >= 0 else 'system'] += 1
        k.ResumeThread(t)
    time.sleep(0.001)
for t in sorted(T, key=lambda t: c0[t] - cpu(t))[:4]:
    print('thread: %.0f%% of a core' % ((cpu(t) - c0[t]) / 1e5 / secs))
    n = sum(hits[t].values())
    for f, c in hits[t].most_common(16): print('   %5.1f%% %s' % (100 * c / n, f))
q.kill()
