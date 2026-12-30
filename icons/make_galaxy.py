# Four variations of the galaxy icon: python make_galaxy.py
import math, os
from concurrent.futures import ThreadPoolExecutor
from make_icons import galaxy, bubbles, render, DEFS, HERE, Image, ImageDraw, ImageFont
RED, BLUE, WARM, NIGHT = (1.0, .10, .16), (.0, .55, 1.0), (1.0, .93, .82), (.012, .012, .05)
zoom = lambda k, body, x=512, y=512: f'<g transform="translate({x} {y}) scale({k}) translate(-512 -512)">{body}</g>'

# A: larger and seen from above
A = f'<defs>{DEFS}</defs><g>{zoom(1.42, galaxy(RED, BLUE, WARM, NIGHT, light=3.2, tilt=.86, turn=-.5))}</g>'

# B: with the name
B = f'''<defs>{DEFS}<linearGradient id="fade" x1="0" x2="0" y1="0" y2="1"><stop stop-color="#03030e" stop-opacity="0"/><stop offset=".5" stop-color="#03030e" stop-opacity=".9"/><stop offset="1" stop-color="#03030e"/></linearGradient></defs>
<rect width="1024" height="1024" fill="#03030e"/><g>{zoom(1.3, galaxy(RED, BLUE, WARM, NIGHT, light=3.2, tilt=.66, turn=-.4), 512, 400)}</g><rect y="600" width="1024" height="424" fill="url(#fade)"/>
<text x="512" y="930" text-anchor="middle" font-family="Segoe UI" font-weight="800" font-size="212" letter-spacing="-4" fill="#fff">Spore<tspan fill="#ff4650">N</tspan><tspan fill="#2fb4ff">X</tspan></text>'''

# C: flat and bold, two arms that taper
def arm(turn, wide=1.0):
    left, right = [], []
    for i in range(91):
        t = i / 90; a = turn + t * 4.3; r = 90 + 350 * t**1.15; w = wide * (165 * math.sin(math.pi * min(1, .16 + t * .84))**.8 + 2)
        x, y = 512 + r * math.cos(a), 512 + r * math.sin(a); nx, ny = math.cos(a), math.sin(a)
        left.append((x + nx*w/2, y + ny*w/2)); right.append((x - nx*w/2, y - ny*w/2))
    return 'M' + ' L'.join(f'{x:.1f} {y:.1f}' for x, y in left + right[::-1]) + 'Z'
star = lambda x, y, r: f'<path fill="#fff" d="M{x} {y-r} Q{x} {y} {x+r} {y} Q{x} {y} {x} {y+r} Q{x} {y} {x-r} {y} Q{x} {y} {x} {y-r}Z"/>'
C = f'''<defs>{DEFS}<radialGradient id="deep"><stop stop-color="#2a2f7a"/><stop offset="1" stop-color="#0b0d2e"/></radialGradient></defs><rect width="1024" height="1024" fill="url(#deep)"/>
<path d="{arm(.5)}" fill="#ff3b45"/><path d="{arm(.5+math.pi)}" fill="#19b5f1"/><path d="{arm(.62, .28)}" fill="#ffa09c"/><path d="{arm(.62+math.pi, .28)}" fill="#a5e8ff"/>
<circle cx="512" cy="512" r="112" fill="#0b0d2e" opacity=".35"/><circle cx="512" cy="512" r="98" fill="#fff6df"/>{star(170, 190, 62)}{star(870, 850, 50)}{star(860, 130, 34)}{star(130, 850, 36)}'''

# D: the galaxy inside a living cell
D = f'''<defs>{DEFS}<radialGradient id="sea" cx=".5" cy=".4" r=".8"><stop stop-color="#23a9b8"/><stop offset=".6" stop-color="#0a5c80"/><stop offset="1" stop-color="#052344"/></radialGradient><clipPath id="in"><circle cx="512" cy="512" r="372"/></clipPath>
<radialGradient id="rim"><stop offset=".78" stop-color="#8dff9a" stop-opacity="0"/><stop offset="1" stop-color="#8dff9a" stop-opacity=".75"/></radialGradient></defs><rect width="1024" height="1024" fill="url(#sea)"/>{bubbles(23, 14)}
<g stroke="#7fe08a" stroke-width="24" stroke-linecap="round">{''.join(f'<path d="M{512+395*math.cos(a):.0f} {512+395*math.sin(a):.0f} L{512+458*math.cos(a+.07):.0f} {512+458*math.sin(a+.07):.0f}"/>' for a in (k*math.pi/14 for k in range(28)))}</g>
<circle cx="512" cy="512" r="372" fill="#03030e"/><g clip-path="url(#in)"><g>{zoom(1.0, galaxy(RED, BLUE, WARM, NIGHT, light=3.2, tilt=.82, turn=-.5))}</g><circle cx="512" cy="512" r="372" fill="url(#rim)"/></g>
<circle cx="512" cy="512" r="384" fill="none" stroke="#a9f7a4" stroke-width="30"/><path d="M 262 352 A 296 296 0 0 1 440 228" fill="none" stroke="#fff" stroke-width="34" stroke-linecap="round" opacity=".75"/>'''

items = [('galaxy_a', 'A  From above', A), ('galaxy_b', 'B  With name', B), ('galaxy_c', 'C  Flat', C), ('galaxy_d', 'D  In a cell', D)]
sheet = Image.new('RGB', (4*286+30, 400), (45, 45, 45)); d = ImageDraw.Draw(sheet); font = ImageFont.truetype('segoeui.ttf', 22)
with ThreadPoolExecutor(2) as pool: pictures = list(pool.map(lambda i: render(i[0], i[2]), items))
for i, im in enumerate(pictures):
    x = 30 + i*286
    sheet.paste(im, (x, 24)); d.text((x, 292), items[i][1], font=font, fill='white'); sheet.paste(im.resize((56, 56), Image.LANCZOS), (x, 330))
sheet.save(os.path.join(HERE, 'galaxy_examples.png'))
