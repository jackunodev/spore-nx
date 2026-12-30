"""Contact sheet of screenshots. usage: python sheet.py folder out.png first last step [columns] (needs Pillow: system Python)"""
import glob, sys
from PIL import Image, ImageDraw
d, out, a, b, st = sys.argv[1], sys.argv[2], *map(int, sys.argv[3:6])
col = int(sys.argv[6]) if len(sys.argv) > 6 else 4
fs = [f for f in sorted(glob.glob(d + '/frame*.png')) if a <= int(f[-9:-4]) <= b][::st]
W, H = 1600 // col, 900 // col
im = Image.new('RGB', (W * col, H * -(-len(fs) // col)))
for i, f in enumerate(fs):
    t = Image.open(f).convert('RGB').resize((W, H)); ImageDraw.Draw(t).text((4, 4), f[-9:-4], fill=(255, 255, 0))
    im.paste(t, (i % col * W, i // col * H))
im.save(out)
