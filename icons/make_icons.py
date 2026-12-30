# Draws the icon candidates (own artwork, nothing from the game): python make_icons.py   (needs numpy, Pillow and Edge)
import base64, io, math, os, random, subprocess, tempfile
import numpy as np
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
EDGE = next(p for p in (r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe', r'C:\Program Files\Microsoft\Edge\Application\msedge.exe', r'C:\Program Files\Google\Chrome\Application\chrome.exe') if os.path.exists(p))
S = 1024

def galaxy(one, two, core, back, tilt=0.62, turn=-0.45, seed=4, light=1.5):
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:S, 0:S].astype(np.float32); x = (x - S/2) / (S/2); y = (y - S/2) / (S/2)
    c, s = math.cos(turn), math.sin(turn); u = x*c - y*s; v = (x*s + y*c) / tilt
    r = np.hypot(u, v) + 1e-4; a = np.arctan2(v, u)
    noise = sum(np.asarray(Image.fromarray(rng.random((n, n)).astype(np.float32)).resize((S, S), Image.BICUBIC)) / (i + 1.5) for i, n in enumerate((10, 24, 60, 150)))
    noise = (noise - noise.min()) / (noise.max() - noise.min())
    img = np.zeros((S, S, 3), np.float32) + np.array(back, np.float32)
    fall = np.exp(-(r / 0.62)**2.4)
    for k, col in enumerate((one, two)):
        d = np.cos(a - 3.6*np.log(r + 0.08) - k*math.pi)
        arm = np.clip((d + 1) / 2, 0, 1)**5 * fall * (0.35 + 1.15*noise)
        img += arm[..., None] * np.array(col, np.float32) * 1.5
        img += (np.clip((d + 1) / 2, 0, 1)**26 * fall * noise**2)[..., None] * 0.9
    img += np.exp(-(r/0.17)**1.5)[..., None] * np.array(core, np.float32) * 1.5
    for _ in range(230):
        px, py, q = rng.integers(8, S-8), rng.integers(8, S-8), rng.random()**4
        w = 1.5 + 5*q; k = 14; yy, xx = np.mgrid[-k:k+1, -k:k+1]
        x0, x1, y0, y1 = max(px-k, 0), min(px+k+1, S), max(py-k, 0), min(py+k+1, S)
        img[y0:y1, x0:x1] += (np.exp(-(xx**2+yy**2)/w**2)*(0.35+0.65*q))[y0-py+k:y1-py+k, x0-px+k:x1-px+k, None]
    b = io.BytesIO(); Image.fromarray((np.clip(1-np.exp(-light*img), 0, 1)*255).astype(np.uint8)).save(b, 'PNG')
    return '<image width="1024" height="1024" href="data:image/png;base64,%s"/>' % base64.b64encode(b.getvalue()).decode()

def eye(x, y, r, iris='#1fb6c9', dark='#0a4a63', look=(0, 0)):
    lx, ly = look; i = r*0.66
    return f'''<circle cx="{x}" cy="{y+r*.08}" r="{r*1.06}" fill="#04122a" opacity=".35"/><circle cx="{x}" cy="{y}" r="{r}" fill="url(#white)"/>
<circle cx="{x+lx}" cy="{y+ly}" r="{i}" fill="{dark}"/><circle cx="{x+lx}" cy="{y+ly}" r="{i*.9}" fill="{iris}"/><ellipse cx="{x+lx}" cy="{y+ly+i*.42}" rx="{i*.62}" ry="{i*.38}" fill="#fff" opacity=".35"/>
<circle cx="{x+lx}" cy="{y+ly}" r="{i*.52}" fill="#050b18"/><circle cx="{x+lx-i*.32}" cy="{y+ly-i*.38}" r="{i*.27}" fill="#fff"/><circle cx="{x+lx+i*.34}" cy="{y+ly+i*.3}" r="{i*.12}" fill="#fff" opacity=".85"/>'''
DEFS = '''<radialGradient id="white" cx=".42" cy=".35" r=".75"><stop offset=".6" stop-color="#fff"/><stop offset="1" stop-color="#b9cfe0"/></radialGradient>
<filter id="soft" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur stdDeviation="26"/></filter><filter id="tiny" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur stdDeviation="9"/></filter>'''
def bubbles(seed, n, colour='#bff6ff'):
    random.seed(seed); o = ''
    for _ in range(n):
        x, y, r = random.randint(20, 1000), random.randint(20, 1000), random.choice((9, 13, 18, 28, 40))
        o += f'<circle cx="{x}" cy="{y}" r="{r}" fill="{colour}" fill-opacity=".10" stroke="{colour}" stroke-opacity=".45" stroke-width="4"/><circle cx="{x-r*.35}" cy="{y-r*.35}" r="{r*.2}" fill="#fff" opacity=".8"/>'
    return o

cell = '''<radialGradient id="sea" cx=".5" cy=".4" r=".8"><stop stop-color="#2fc4cf"/><stop offset=".55" stop-color="#0b6f95"/><stop offset="1" stop-color="#062a52"/></radialGradient>
<radialGradient id="body" cx=".4" cy=".28" r=".85"><stop stop-color="#e8ff8a"/><stop offset=".45" stop-color="#8fdc3a"/><stop offset="1" stop-color="#1f8a3f"/></radialGradient>'''
tail = 'M 330 640 C 215 690 245 795 150 800 S 70 890 20 860'
A = f'''<defs>{DEFS}{cell}</defs><rect width="1024" height="1024" fill="url(#sea)"/><ellipse cx="560" cy="180" rx="430" ry="150" fill="#d8fff6" opacity=".22" filter="url(#soft)"/>{bubbles(11, 15)}
<ellipse cx="590" cy="600" rx="370" ry="300" fill="#02203f" opacity=".5" filter="url(#soft)"/>
<path d="{tail}" fill="none" stroke="#14602f" stroke-width="62" stroke-linecap="round"/><path d="{tail}" fill="none" stroke="#7fd23c" stroke-width="40" stroke-linecap="round"/>
<g stroke-linecap="round" fill="none" stroke="#14602f" stroke-width="46"><path d="M470 268 L425 165"/><path d="M640 245 L655 130"/><path d="M455 790 L395 890"/><path d="M630 815 L640 925"/></g>
<g stroke-linecap="round" fill="none" stroke="#b6ee55" stroke-width="26"><path d="M470 268 L425 165"/><path d="M640 245 L655 130"/><path d="M455 790 L395 890"/><path d="M630 815 L640 925"/></g>
<path d="M 280 545 C 270 340 440 225 620 232 C 830 240 945 380 940 540 C 935 720 800 830 610 828 C 420 826 290 730 280 545 Z" fill="url(#body)" stroke="#14602f" stroke-width="22"/>
<g fill="#2f9e45" opacity=".55"><circle cx="385" cy="590" r="38"/><circle cx="445" cy="700" r="27"/><circle cx="395" cy="475" r="22"/><circle cx="545" cy="755" r="20"/></g>
<path d="M 380 400 C 440 300 560 270 660 278" fill="none" stroke="#fff" stroke-width="34" stroke-linecap="round" opacity=".6"/>
{eye(655, 485, 178, look=(28, 12))}<path d="M 690 735 Q 790 745 850 665" fill="none" stroke="#0f4a28" stroke-width="28" stroke-linecap="round"/>'''

B = f'''<defs>{DEFS}</defs>{galaxy((1.0, .10, .16), (.0, .55, 1.0), (1.0, .93, .82), (.012, .012, .05))}'''

C = f'''<defs>{DEFS}<radialGradient id="glow"><stop offset=".25" stop-color="#fff" stop-opacity=".9"/><stop offset="1" stop-color="#fff" stop-opacity="0"/></radialGradient></defs>
{galaxy((.85, .22, 1.0), (.15, .75, 1.0), (.9, .8, 1.0), (.03, .01, .09), tilt=.9, seed=9)}<circle cx="512" cy="512" r="330" fill="url(#glow)" opacity=".75"/>{eye(512, 512, 225, iris='#ffb52e', dark='#a83a0b')}'''

D = f'''<defs>{DEFS}<radialGradient id="sky" cx=".5" cy=".55" r=".75"><stop stop-color="#5b2fa8"/><stop offset=".6" stop-color="#241257"/><stop offset="1" stop-color="#0a0626"/></radialGradient>
<radialGradient id="land" cx=".35" cy=".28" r=".85"><stop stop-color="#5fe3e8"/><stop offset=".55" stop-color="#1a90c4"/><stop offset="1" stop-color="#0b2f73"/></radialGradient><clipPath id="disc"><circle cx="512" cy="610" r="300"/></clipPath>
<linearGradient id="ring" x1="0" x2="1"><stop stop-color="#16b7e8"/><stop offset=".48" stop-color="#d8f6ff"/><stop offset=".52" stop-color="#ffd9d6"/><stop offset="1" stop-color="#ff3b45"/></linearGradient></defs>
<rect width="1024" height="1024" fill="url(#sky)"/>'''
random.seed(5)
D += ''.join(f'<circle cx="{random.randint(10,1014)}" cy="{random.randint(10,1014)}" r="{random.choice((2,3,4,6))}" fill="#fff" opacity="{random.uniform(.4,1):.2f}"/>' for _ in range(80))
back, front = 'M 70 700 A 460 120 -14 0 1 954 520', 'M 70 700 A 460 120 -14 0 0 954 520'
D += f'''<path d="{back}" fill="none" stroke="url(#ring)" stroke-width="44" stroke-linecap="round" opacity=".55"/><circle cx="512" cy="610" r="335" fill="#6fe9ff" opacity=".35" filter="url(#soft)"/>
<g stroke="#2c7d2e" stroke-width="44" stroke-linecap="round"><path d="M400 370 L350 215"/><path d="M624 370 L674 215"/></g><g stroke="#a4e64c" stroke-width="22" stroke-linecap="round"><path d="M400 370 L350 215"/><path d="M624 370 L674 215"/></g>
<circle cx="512" cy="610" r="300" fill="url(#land)"/><g clip-path="url(#disc)"><g fill="#8fdc4a" stroke="#4aa63a" stroke-width="10"><path d="M190 500 C 260 350 420 290 560 320 C 660 345 600 420 520 430 C 430 445 420 520 330 540 C 270 555 220 580 190 500Z"/><path d="M640 800 C 700 720 860 700 840 800 C 820 900 640 940 600 880 C 590 850 620 830 640 800Z"/><path d="M250 760 C 330 720 400 780 380 840 C 350 900 230 860 250 760Z"/></g><circle cx="600" cy="530" r="430" fill="none" stroke="#04103c" stroke-width="150" opacity=".32" filter="url(#soft)"/></g>
{eye(350, 200, 92, look=(12, 12))}{eye(674, 200, 92, look=(-12, 12))}<path d="{front}" fill="none" stroke="#0a0626" stroke-width="64" opacity=".35"/><path d="{front}" fill="none" stroke="url(#ring)" stroke-width="44" stroke-linecap="round"/>'''

def render(name, body):
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
        page, shot = os.path.join(t, 'a.html'), os.path.join(t, 'a.png')
        open(page, 'w', encoding='utf8').write(f'<body style="margin:0;overflow:hidden"><svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">{body}</svg>')
        subprocess.run([EDGE, '--headless', '--disable-gpu', '--hide-scrollbars', '--no-first-run', '--user-data-dir=' + os.path.join(t, 'p'), '--window-size=1024,1200', '--screenshot=' + shot, 'file:///' + page.replace('\\', '/')], check=True, capture_output=True, timeout=60)
        im = Image.open(shot).convert('RGB').crop((0, 0, 1024, 1024)).resize((256, 256), Image.LANCZOS)
    im.save(os.path.join(HERE, name + '.jpg'), quality=95, subsampling=0, progressive=False)       # what the Switch expects: 256 x 256, baseline JPEG
    return im

if __name__ == '__main__':
    items = [('1_cell', 'Cell', A), ('2_galaxy', 'Galaxy', B), ('3_eye', 'Galaxy eye', C), ('4_planet', 'Planet creature', D)]
    sheet = Image.new('RGB', (4*286+30, 400), (45, 45, 45)); d = ImageDraw.Draw(sheet); font = ImageFont.truetype('segoeui.ttf', 22)
    for i, (name, title, body) in enumerate(items):
        im = render(name, body); x = 30 + i*286
        sheet.paste(im, (x, 24)); d.text((x, 292), f'{i+1}  {title}', font=font, fill='white'); sheet.paste(im.resize((56, 56), Image.LANCZOS), (x, 330))
    sheet.save(os.path.join(HERE, 'examples.png'))
