"""Pictures side by side. usage: python four.py out.png a.png b.png ... (needs Pillow: system Python)"""
import sys
from PIL import Image
f = sys.argv[2:]
im = Image.new('RGB', (1600, 450 * -(-len(f) // 2)))
for i, p in enumerate(f):
    im.paste(Image.open(p).convert('RGB').resize((800, 450)), (i % 2 * 800, i // 2 * 450))
im.save(sys.argv[1])
