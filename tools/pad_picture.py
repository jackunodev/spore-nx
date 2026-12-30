"""The pictures of the Control Settings page: a controller instead of the mouse and the keyboard.

pad_picture.py SPORE_FOLDER OUT_FOLDER     (needs Pillow; run once, tools/hints.py puts the results into the package)

Writes sheet.png (the page's own picture sheet with the new parts in its empty places) and page.spui (the layout, with its twelve
picture windows moved to the new parts). runtime/hints.c chooses which windows a row shows.
"""
import io, os, struct, sys
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dbpf

SHEET, PAGE = (0x2f7d0004, 0x31a44893, 0x5167b2f5), (0x250fe9a2, 0x40464200, 0x2f12184d)
S = 8                                           # drawn this much larger, then reduced
W, H = 176, 112                                 # the controller
AT = (26, 56)                                   # its place on the page
STICKS, A, B = [(48, 48), (112, 76)], (146, 50), (133, 62)
# parts of the sheet: x, y, width, height
PAD, TRIGGERS, STICK, DISC_A, DISC_B, BUMPER = (70, 384, W, H), (70, 498, W, 12), (176, 332, 28, 28), (206, 332, 16, 16), (224, 332, 16, 16), (176, 362, 44, 8)


def canvas(w, h):
    im = Image.new('L', (w * S, h * S), 0)
    return im, ImageDraw.Draw(im)
def box(b): return [v * S for v in b]
def disc(d, x, y, r, **k): d.ellipse(box((x - r, y - r, x + r, y + r)), **k)
def letter(d, x, y, t, fill): d.text((x * S, y * S), t, font=ImageFont.truetype('arialbd.ttf', 11 * S), fill=fill, anchor='mm')


def pictures():
    line = 2 * S
    im, d = canvas(W, H)                        # controller
    d.rounded_rectangle(box((14, 26, 162, 96)), 28 * S, outline=255, width=line)
    for x in (4, W - 44): d.rounded_rectangle(box((x, 44, x + 40, 110)), 19 * S, outline=255, width=line)
    d.rounded_rectangle(box((16, 28, 160, 94)), 26 * S, fill=0)
    for x in (4, W - 44): d.rounded_rectangle(box((x + 2, 46, x + 38, 108)), 17 * S, fill=0)
    for x in (20, W - 64):
        d.rounded_rectangle(box((x, 0, x + 44, 12)), 5 * S, outline=150, width=line)
        d.rounded_rectangle(box((x, 15, x + 44, 23)), 4 * S, outline=150, width=line)
    for x, y in STICKS: disc(d, x, y, 13, outline=255, width=line); disc(d, x, y, 8, fill=110)
    d.rounded_rectangle(box((60, 66, 68, 88)), S, fill=110); d.rounded_rectangle(box((53, 73, 75, 81)), S, fill=110)
    for (x, y), t in ((A, 'A'), (B, 'B'), ((133, 38), 'X'), ((120, 50), 'Y')): disc(d, x, y, 7, fill=110); letter(d, x, y, t, 255)
    yield PAD, im
    im, d = canvas(W, 12)
    for x in (20, W - 64): d.rounded_rectangle(box((x, 0, x + 44, 12)), 5 * S, fill=255)
    yield TRIGGERS, im
    im, d = canvas(28, 28)
    disc(d, 14, 14, 13, fill=255); disc(d, 14, 14, 10, fill=60); disc(d, 14, 14, 8, fill=255)
    yield STICK, im
    for where, t in ((DISC_A, 'A'), (DISC_B, 'B')):
        im, d = canvas(16, 16); disc(d, 8, 8, 8, fill=255); letter(d, 8, 8, t, 0); yield where, im
    im, d = canvas(44, 8); d.rounded_rectangle(box((0, 0, 44, 8)), 4 * S, fill=255); yield BUMPER, im


def layout(data):
    data = bytearray(data)
    find = lambda pattern, at: data.index(pattern, at)
    part = {}                                   # window: place of its rectangle, place of its picture's number, that number
    for ident in range(0x67a0ab3, 0x67a0abf):
        if ident == 0x67a0abd: continue         # the text
        at = data.index(struct.pack('<I', ident))
        rect = find(b'\x05\xb0\xc1\xee\x10\x00\x01\x00', at) + 8
        image = find(b'\x07\xb0\xc1\xee\x13\x00\x01\x00', at) + 8
        part[ident & 0xff] = rect, image, struct.unpack_from('<H', data, image)[0]
    old = {'left': (0, 284, 32, 340), 'right': (34, 284, 66, 340), 'wheel': (242, 0, 253, 30), 'keys': (85, 105, 222, 208), 'board': (0, 0, 137, 103), 'mouse': (0, 105, 83, 234)}
    new = {'left': DISC_A, 'right': DISC_B, 'wheel': TRIGGERS, 'keys': STICK, 'board': BUMPER, 'mouse': PAD}
    for k in old:
        a = b'\x02\x00\xbe\x01\x10\x00\x01\x00' + struct.pack('<4f', *(v / s for v, s in zip(old[k], (256, 512, 256, 512))))
        hits = [i for i in range(len(data) - 24) if data[i:i + 8] == a[:8] and all(abs(p - q) < .003 for p, q in zip(struct.unpack_from('<4f', data, i + 8), struct.unpack('<4f', a[8:])))]
        assert len(hits) == 1, (k, hits)
        x, y, w, h = new[k]
        struct.pack_into('<4f', data, hits[0] + 8, x / 256, y / 512, (x + w) / 256, (y + h) / 512)
    board, stick, wheel = part[0xb6][2], part[0xbb][2], part[0xb9][2]
    def put(ident, x, y, w, h, image=None):
        rect, at, _ = part[ident]
        struct.pack_into('<4f', data, rect, AT[0] + x, AT[1] + y, AT[0] + x + w, AT[1] + y + h)
        if image is not None: struct.pack_into('<H', data, at, image)
    put(0xb3, 0, 0, W, H)
    put(0xb7, A[0] - 8, A[1] - 8, 16, 16)
    put(0xb8, B[0] - 8, B[1] - 8, 16, 16)
    put(0xb9, 0, 0, W, 12)
    put(0xbb, STICKS[0][0] - 14, STICKS[0][1] - 14, 28, 28)
    put(0xba, STICKS[1][0] - 14, STICKS[1][1] - 14, 28, 28, stick)
    put(0xbe, 20, 15, 44, 8, board)
    put(0xbc, W - 64, 15, 44, 8, board)
    print({hex(k): v[2] for k, v in part.items()})
    return bytes(data)


def main():
    folder, out = sys.argv[1:3]
    found = {}
    for name in ('Data/Spore_Graphics.package', 'Data/PatchData.package'):
        for t, g, i, read in dbpf.index('%s/%s' % (folder, name)):
            if (t, g, i) in (SHEET, PAGE): found[t, g, i] = read()
    sheet = Image.open(io.BytesIO(found[SHEET])).convert('RGBA')
    for (x, y, w, h), im in pictures():
        assert not sheet.crop((x, y, x + w, y + h)).getchannel('A').getbbox(), (x, y)
        white = Image.new('RGBA', (w, h), (255, 255, 255, 0))
        white.putalpha(im.resize((w, h), Image.LANCZOS))
        sheet.paste(white, (x, y))
    os.makedirs(out, exist_ok=True)
    sheet.save(out + '/sheet.png')
    open(out + '/page.spui', 'wb').write(layout(found[PAGE]))
if __name__ == '__main__': main()
