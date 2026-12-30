"""Minimal PE32 reader: flat image at its preferred base, relocations and imports."""
import os, struct

GAME = os.environ.get('SPORE_DIR', 'C:/Games/SPORE')          # the installed game
EXE = GAME + '/SporebinEP1/SporeApp.exe'


class PE:
    def __init__(self, path):
        d = open(path, 'rb').read()
        u = lambda f, o: struct.unpack_from('<' + f, d, o)
        pe = u('I', 0x3c)[0]
        nsec = u('H', pe + 6)[0]
        opt = pe + 24
        self.base = u('I', opt + 28)[0]
        self.entry = self.base + u('I', opt + 16)[0]
        self.image_size = u('I', opt + 56)[0]
        self.image = bytearray(self.image_size)
        self.sections = {}
        so = opt + u('H', pe + 20)[0]
        for i in range(nsec):
            name, vs, va, rs, ra = u('8sIIII', so + 40 * i)
            n = min(vs, rs)
            self.image[va:va + n] = d[ra:ra + n]
            self.sections[name.rstrip(b'\0').decode()] = (self.base + va, self.base + va + vs)
        self.dirs = [u('II', opt + 96 + 8 * i) for i in range(16)]
        self.relocs = self._relocs()
        self.imports = self._imports()

    def u32(self, va):
        return struct.unpack_from('<I', self.image, va - self.base)[0]

    def bytes(self, va, n):
        return bytes(self.image[va - self.base:va - self.base + n])

    def cstr(self, va):
        o = va - self.base
        return self.image[o:self.image.index(b'\0', o)].decode('latin1')

    def _relocs(self):
        rva, size = self.dirs[5]
        out, p = set(), rva
        while p < rva + size:
            page, n = struct.unpack_from('<II', self.image, p)
            if n < 8:
                break
            for e in struct.unpack_from('<%dH' % ((n - 8) // 2), self.image, p + 8):
                if e >> 12 == 3:
                    out.add(self.base + page + (e & 0xfff))
            p += n
        return out

    def _imports(self):
        out, p = {}, self.base + self.dirs[1][0]
        while True:
            ilt, _, _, name, iat = struct.unpack_from('<5I', self.image, p - self.base)
            if not name:
                return out
            dll, i = self.cstr(self.base + name), 0
            while True:
                t = self.u32(self.base + (ilt or iat) + 4 * i)
                if not t:
                    break
                out[self.base + iat + 4 * i] = dll + '!' + (
                    '#%d' % (t & 0xffff) if t >> 31 else self.cstr(self.base + t + 2))
                i += 1
            p += 20
