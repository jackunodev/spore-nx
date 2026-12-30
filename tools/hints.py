"""Make the package that renames keys and mouse buttons to Switch buttons in the game's English texts.

usage: hints.py SPORE_FOLDER OUT.package [-v]      -v prints every changed line
The result contains the game's own texts: for the owner of that copy only. It belongs in the DataEP1 folder on the SD card,
where the game loads every .package and lets it replace what it already has.
"""
import collections, hashlib, os, re, struct, sys, tempfile
import dbpf

TEXT, GROUP, ENGLISH = 0x2fac0b6, 0x2fabf01, 0x7080db55         # ENGLISH: "en-us"
LOOK = 'right stick'

# On-screen texts, by file and line.
EXACT = {
    0xad7b2086: {0x058b6240: 'Show FPS Counter',
                 0x088b63b4: 'Follow the pointer (pointer controls)', 0x088b63b7: 'Rotate the map with B (pointer controls)',
                 0x090a50a1: 'Move the left stick', 0x090a50a2: 'Press A', 0x090a50a3: 'Hold A and move the pointer', 0x090a50a4: 'Press B',
                 0x090a50a5: 'Hold B and move the pointer', 0x090a50a6: 'ZL and ZR', 0x090a50a7: 'Move the right stick',
                 0x090a50a8: 'Move the right stick', 0x090a50aa: 'Move the left stick', 0x090a50ab: 'Move the right stick', 0x090a50ac: 'Move the right stick'},
    0x841536d5: {0x08: 'Backspace', 0x09: 'Y', 0x10: 'R', 0xa0: 'R', 0xa1: 'R', 0x1b: '+', 0x20: 'X', 0x12: '-', 0xa4: '-', 0xa5: '-',
                 0x31: 'Up', 0x32: 'Right', 0x33: 'Down', 0x34: 'Left', 0x3e8: 'A', 0x3e9: 'Right Stick', 0x3ea: 'B'},
    0x8ac9ebc7: {1: 'Move the left stick to swim'},
    0x86c3d54f: {0xedda5389: 'Point at a part and press ZL or ZR to scale it', 0x1ff46afa: 'Move the right stick to rotate the camera'},
    0xa2eee226: {0x064d36e9: 'Press ZL and ZR to zoom the camera in and out', 0x7434286a: 'Hold L or R to rotate the camera', 0x069c5ff1: 'Hold L or R to rotate the camera',
                 0x1e442937: 'Move the right stick to pan the camera', 0xf4085b9f: 'Hold A and drag a box around multiple tribe members to command them as a group.'},
    0xa4ca14e9: {0x78902403: 'Hold L or R to rotate the camera', 0x069c5fae: 'Hold L or R to rotate the camera', 0x0e55eca8: 'Move the right stick to pan the camera',
                 0xa3c7ad83: 'Press ZL and ZR to zoom the camera', 0x93cbc498: 'With a vehicle selected, point at an opposing city and press B to attack',
                 0x9c85ff01: 'Press A on your vehicle, or hold A and drag a box around it, to select it'},
    0xa6f12743: {0xc0f3d187: 'Use <hinticon> or hold ZL to exit to the solar system.', 0x935db087: 'Use <hinticon> or hold ZL to exit to the galactic view.',
                 0xd2ba2dcc: 'Select the animal in your cargo hold, then press A to drop it off in a city.', 0x04f5a823: 'Move the left stick to fly your spaceship.',
                 0x065688dd: 'Move the left stick to fly your spaceship.', 0x0656887f: "Press ZL and ZR to change your spaceship's height."},
    0xa8ca1abd: {0x064a7f33: 'Move the right stick to rotate the camera', 0x064a711a: 'Move the left stick to walk'},
    0xaecea11d: {0x352d0fdd: 'Press + to stop the game and open the menu', 0x18469ae0: 'Click on <hinticon> to open the Sporeguide'},
    0xffb44c0a: {6: 'Hold ZL to leave planet and solar system.', 9: 'Hold ZL to leave the planet. Continue to hold it once in the solar system to enter interstellar space.'},
    0x47808f9e: {2: 'Move the left stick to fly, and press ZL and ZR to change altitude.'},
}
# Texts the game does not have; runtime/hints.c asks for them.
NEW = {0xad7b2086: {0x090a50b0: 'Hold L or R', 0x090a50b1: 'Hold L and move the right stick', 0x090a50b2: 'Hold A and move the left stick', 0x090a50b3: 'Hold A and move the right stick'}}
# The game's longer sentences are not written out here, only their length and hash.  hints.py hash "SENTENCE"  prints them.
H = collections.namedtuple('H', 'length hash')
def digest(text): return int(hashlib.sha1(text.lower().encode()).hexdigest()[:16], 16)


# Parts of longer on-screen texts, by file.
PARTS = {
    0x0855a5f2: [('Double-clicking on', 'Pressing A twice on'), (H(145, 0x6f017a0cd52dcaba),
                  'Press A to select your vehicles, or hold A and drag a box to select a fleet. Press B to send them to a target.'),
                 (H(42, 0x44c18ce3164dd887), 'ZL and ZR zoom, L and R rotate.'), ('by hitting the "L" key at any time', 'by pressing the right stick at any time'),
                 ('press the ESC key', 'press +')],
    0x47808f9e: [(H(134, 0x4ef118a9a2a38a5a), 'Move the left stick to fly your spaceship. Press ZL and ZR to raise and lower your elevation.'),
                 ('by Left Clicking the item', 'by pressing A on the item'), ('by left clicking the mini map', 'by pressing A on the mini map'), ('left click on one', 'press A on one'), ('with the Middle Mouse Wheel', 'with ZL'), ('Left Click on the creature', 'press A on the creature'),
                 ('hold down the Left Mouse Button', 'hold down A'), ('Hold the Left Mouse Button on', 'hold A on'), (H(92, 0x9ae0610a2691111a), 'Move the left stick to fly your spaceship.'),
                 (H(42, 0xc58adf75be12dcce), 'press ZL and ZR')],
    0x7153bbb1: [('Press Spacebar in Test Drive Mode', 'Press X in Test Drive Mode')],
    0xb7b7acea: [(H(53, 0x7727fb72855bbb9e), 'Moving the camera: Move the right stick.'), ('and use the mouse wheel.', 'and press ZL or ZR.')],
    0xbeb528cb: [('by pressing the DELETE key while', 'by holding L and R together while')],
    0xc4926231: [(H(61, 0x72a95a4655e31ea1), '')],
}
# Help pages: rules in this order. The stages move differently.
MAC = r'[;,.]? ?on the Mac, hold Command, ?Option and left mouse button\.?'
SPACE, CREATURE = 0x17273077, 0x02d4eea8
STAGE = {
    SPACE: [(H(149, 0x51ad8ba4ff6a173c), 'Move the left stick in the direction you wish to fly.'),
            (r'Use the up arrow or the W key', 'Push the left stick up'), (r'Use the down arrow or S key', 'Pull the left stick down'), (r'Use the A key or left arrow', 'Push the left stick left'),
            (r'Use the D key or right arrow', 'Push the left stick right'), (r'Use the E key to strafe right', 'Hold L and move the right stick to turn the camera'), (r'Use the Q key to strafe left', 'Move the right stick to point'),
            (H(62, 0xbf2b60ca688f8770), 'Press ZL and ZR, or use the + and - interface icons,'), (r'Use CTRL \+ or - to power jump to', 'Hold ZL to go up to'),
            (H(73, 0x368d8a58f6b20337), 'Note: You can fly in any direction with the left stick.'),
            (r'scroll the mouse wheel to fly up', 'hold ZL to fly up'), (r'scroll the mouse wheel to fly down', 'hold ZR to fly down'), (r'Keyboard Camera Controls', 'Camera Controls'),
            (r'Use the W key or up arrow', 'Push the left stick up'), (r'Use the S key or down arrow', 'Pull the left stick down'), (r'Use the &lt; and &gt; keys', 'Hold L and move the right stick'),
            (H(42, 0xc10fb1d48be86127), 'Use the zoom icons or ZL and ZR to zoom'), (H(74, 0xe884690dabfaa55a), ''),
            (H(219, 0x4fa44f1c0a4610c1),
             'The first four tools in each bin can also be chosen with the directional buttons: up 1, right 2, down 3, left 4.'),
            (r'press - to gain altitude', 'press ZL to gain altitude'), (H(48, 0xd4b93bcf3e18edf9), 'Point at the planet and press A')],
    CREATURE: [(r'Hold down the right mouse button and move the mouse (.*)', r'Move the right stick \1'), (r'&lt; - Camera Rotate Left', 'Right stick left - Camera Rotate Left'), (r'&gt; - Camera Rotate Right', 'Right stick right - Camera Rotate Right'),
               (r'~ \+ - Camera Zoom In', '~ ZR - Camera Zoom In'), (r'~ - - Camera Zoom Out', '~ ZL - Camera Zoom Out'), (r'Mouse Controls:', 'Pointer Controls:'),
               (H(52, 0x795c677c0b4015d8), 'Hold L and move the right stick to point, then press or hold A to move'), (r'Keyboard Shortcuts for', 'Buttons for'), (r'Keyboard Controls:', 'Moving:'),
               (r'W or Up Arrow', 'Left stick up'), (r'A or Left Arrow', 'Left stick left'), (r'S or Down Arrow', 'Left stick down'), (r'D or Right Arrow', 'Left stick right'),
               (r'Q or E - Strafe left or right', 'Right stick - Look around'), (r'Backspace - Mating Call', 'Mating Call - in the social stance, or from a nest'), (r'Spacebar - Jump', 'B - Jump'),
               (H(44, 0x95195f4d85f09141), "'Sneak' - click its icon"), (r"SHIFT - Toggle", 'R - Toggle'), (H(40, 0x393e75c8c0b307f2), 'there are buttons you can use'),
               (r'~ 1 - Use', '~ Up - Use'), (r'~ 2 - Use', '~ Right - Use'), (r'~ 3 - Use', '~ Down - Use'), (r'~ 4 - Use', '~ Left - Use')],
}
RULES = [
    (MAC, '.'), (H(42, 0xe6a8949a3c78bc77), 'default set of controls'), (r'(?<=on)  right mouse button', ' the right mouse button'), (r"\bW' or 'Up Arrow'", 'Left stick up'), (r"\bA' or 'Left Arrow'", 'Left stick left'), (r"\bS' or 'Down Arrow'", 'Left stick down'), (r"\bD' or 'Right Arrow'", 'Left stick right'),
    (H(46, 0xedf60362492b8ac1), 'You can also use these controls:'), (r'Keyboard Controls', 'More Controls'), (r'Mouse Controls', 'Pointer Controls'),
    (r'(,? or) press (the )?"?B"? key on your keyboard', ''), (r'Or, press the "B" key on your keyboard', 'Or, open it from the main menu'), (r', or press B on your keyboard', ''), (r'press "H" or open', 'open'),
    (H(70, 0x56724244ab546def), ''), (H(64, 0xa2820857b46062ad), ''), (H(67, 0x76bcda5abcfe1ec1), 'click and drag'),
    (H(62, 0x3ff3a45026f2b059), 'Or, move the right stick to rotate'), (r'Hold down the right mouse button and drag (the city|on the background) to rotate', 'Move the right stick to rotate'),
    (r'(Or, )?hold both the (left and right|right and left) mouse buttons down,? and move the mouse left or right', 'Hold L or R to rotate the camera'),
    (r'(Or, )?hold both the (left and right|right and left) mouse buttons down,? and move the mouse up and down', 'Press ZL and ZR to change the angle with the height'),
    (r'(Or, )?hold the middle mouse button( down)?,? and move the mouse left or right', 'Or, with the pointer controls (- button), move the right stick left or right'),
    (r'(Or, )?hold the middle mouse button( down)?,? and move the mouse up and down', 'Or, with the pointer controls (- button), move the right stick up and down'),
    (r'(Or, )?hold +the +right mouse button down and move the (mouse|pointer)', 'Or, hold B and move the pointer'), (r'use (the|your) mouse wheel(?! or)', 'press ZL and ZR'), (r'(?<=, )Press', 'press'),
    (r'(Or, )?hold down the Shift key and scroll the middle mouse wheel', 'Hold L and press ZL and ZR'), (r'The (W,A,S,D or Arrow|Arrow) keys on the keyboard also pan', 'The right stick also pans'),
    (r'scroll the (middle )?mouse wheel or us(e|ing) the up or down arrow( on your keyboard)?', 'press ZL or ZR'), (r'Use the mouse wheel or the up or down arrow( on your keyboard)?', 'Press ZL or ZR'), (r'scroll the (middle )?mouse wheel', 'press ZL and ZR'),
    (r'The &lt; and &gt; keys also rotate', 'The right stick, or L and R in a village or city, also rotates'), (r'use the &lt; and &gt; keys', 'use the right stick'), (r'(The|Or, the) \+ and - keys (also )?zoom', 'ZR and ZL zoom'), (r'(hold|use) the \+ and - keys', r'\1 ZR and ZL'),
    (r'(holding|hold|holds)( down)? the (ALT) key( on your keyboard)?', r'\1 the - button'), (r'(holding|hold) down the ALT key', r'\1 down the - button'),
    (r'hold down the tab key', 'hold the right stick pressed'), (r'holding down the tab key', 'holding the right stick pressed'), (r'(hold|holding)( down)? (the )?shift key( down)?', r'\1 L'), (r'continue to hold shift', 'continue to hold L'),
    (r'(hold|holding)( down)? the +(ctrl|control) key( down)?', r'\1 R (pointer controls)'), (r'continue to hold CTRL', 'continue to hold R'), (r'reposition the block with your mouse', 'reposition the block with the pointer'),
    (r'The spacebar directs', 'X directs'), (r'press the spacebar', 'press X'), (r'individual vehicles', 'individual vehicles'),
    (H(58, 0x957f506a5ca43710), 'Move the left stick to move your cell'), (r'left mouse button clicking', 'pressing A'), (r'via left mouse click on', 'by pressing A on'), (r'left mouse click(s)?( on)?', r'press A on'), (r'right mouse (button )?click on', 'press B on'),
    (r'click (with )?the right mouse button on', 'press B on'), (r'clicking the left mouse button on', 'pressing A on'), (r'press the delete key on your keyboard', 'hold L and R together'), (r'press Delete on your keyboard', 'hold L and R together'),
    (H(73, 0x162debb0b6050dab), 'pressing ZL or ZR'), (r'arrow keys next', 'arrows next'), (r'(using|with) the Right Mouse Button', 'with B'),
    (r'Hold( down)? the left mouse button', r'Hold A'), (r'the left mouse button', 'A'), (r'the right mouse button', 'B'), (r'the middle mouse button', 'the ' + LOOK),
    (r'recognize the mouse buttons', 'recognize the A and B buttons'), (r'(your|the) mouse (cursor|pointer)', 'the pointer'), (r'\b(your|the) mouse\b(?! wheel)', 'the pointer'), (r'the mouse wheel', 'ZL and ZR'),
]
EP1 = [
    (H(77, 0x71c25c0d73ebe442), 'Hold B and move the pointer over the Planet to look around'),
    (H(128, 0x74cbfbd69f541969), 'Move the right stick to Rotate and Pitch the camera.'),
    (r'Use the Mouse Wheel to Zoom', 'Press ZL and ZR to Zoom'), (r'Alt-Drag on the marker', 'Hold the - button and drag the marker'), (r'hold ALT and Left-Click then drag', 'hold the - button and A, then drag'), (r'Alt and Drag t copy', 'Hold the - button and drag to copy'),
    (H(49, 0x16324f82a14c0beb), 'holding L and pressing ZL or ZR'), (H(51, 0x0f34a3b86c742223), 'Hold L and press ZL or ZR'), (r'Hold the Tab key and mouse over', 'Hold the right stick pressed and point at'),
    (r'\bRight-Click on', 'Press B on'), (r'\bLeft-Clicking', 'clicking'), (r'\bLeft-Click\b', 'Click'), (r'\bleft-clicking\b', 'clicking'), (r'\bleft-click\b', 'click'),
]


def case(new):                      # a capital letter where the original had one
    def f(m):
        s, was = m.expand(new), m[0].lstrip()[:1]
        if s[:1].isalpha() and was.isalpha() and s[1:2].islower(): s = (s[0].upper() if was.isupper() else s[0].lower()) + s[1:]
        return s
    return f


def swap(line, h, new):              # like re.sub for a sentence known by its hash, in capitals or not
    at = 0
    while at + h.length <= len(line):
        if digest(line[at:at + h.length]) == h.hash:
            s, was = new, line[at:].lstrip()[:1]
            if s[:1].isalpha() and was.isalpha() and s[1:2].islower(): s = (s[0].upper() if was.isupper() else s[0].lower()) + s[1:]
            line, at = line[:at] + s + line[at + h.length:], at + len(s)
        else: at += 1
    return line


def change(instance, line, ident, ep1):
    if instance in EXACT and ident in EXACT[instance]: return EXACT[instance][ident]
    for a, b in PARTS.get(instance, ()): line = swap(line, a, b) if isinstance(a, H) else line.replace(a, b)
    if ep1: rules = EP1
    elif line.startswith('~guide'): rules = STAGE.get(instance, []) + RULES
    else: return line
    for a, b in rules: line = swap(line, a, b) if isinstance(a, H) else re.sub(a, case(b), line, flags=re.I if rules is not EP1 else 0)
    return line


def texts(folder):
    seen = {}
    for t, g, i, read in dbpf.index(folder + '/Data/Locale/en-us/Text.package'):
        if t == TEXT and g == GROUP: seen[i] = (read(), 0)
    for name in ('Spore_EP1_Locale_01', 'Spore_EP1_Locale_02'):
        for t, g, i, read in dbpf.index('%s/DataEP1/%s.package' % (folder, name)):
            if i != ENGLISH: continue
            fd, tmp = tempfile.mkstemp(); os.write(fd, read()); os.close(fd)
            for t2, g2, i2, read2 in list(dbpf.index(tmp)):
                if t2 == TEXT and g2 == GROUP: seen[i2] = (read2(), 1)
    return seen


def main():
    if sys.argv[1] == 'hash': return print('H(%d, 0x%016x)' % (len(sys.argv[2]), digest(sys.argv[2])))
    folder, out = sys.argv[1:3]
    items, count, left = [], 0, []
    used = set()
    for inst, (data, ep1) in sorted(texts(folder).items()):
        eol = '\r\n' if b'\r\n' in data else '\n'
        lines, new = data.decode('utf-8').split(eol), []
        for l in lines:
            m = re.match(r'(\ufeff?0x([0-9a-fA-F]+)\s)(.*)', l)
            s = l
            if m:
                ident = int(m[2], 16)
                s = m[1] + change(inst, m[3], ident, ep1)
                if inst in EXACT and ident in EXACT[inst]: used.add((inst, ident))
                if s != l:
                    count += 1
                    if '-v' in sys.argv: print('%08x %s\n      -> %s' % (inst, l[:400], s[len(m[1]):][:400]))
                if re.search(r'(?i)mouse|keyboard|spacebar|\bctrl\b|\balt\b|\bshift key|arrow keys?\b|\bkeys? on\b|-click', s): left.append('%08x %s' % (inst, s[:260]))
            new.append(s)
        for ident, s in NEW.get(inst, {}).items(): new.insert(-1 if not new[-1] else len(new), '0x%08x %s' % (ident, s))
        if new != lines: items.append((TEXT, GROUP, inst, eol.join(new).encode('utf-8')))
    art = os.path.dirname(os.path.abspath(out))     # made by tools/pad_picture.py
    for name, key in (('sheet.png', (0x2f7d0004, 0x31a44893, 0x5167b2f5)), ('page.spui', (0x250fe9a2, 0x40464200, 0x2f12184d))): items.append((*key, open(art + '/' + name, 'rb').read()))
    dbpf.write(out, items)
    print('%d lines in %d files changed, %s: %d KB' % (count, len(items), out, os.path.getsize(out) // 1024))
    missing = [(hex(i), hex(k)) for i in EXACT for k in EXACT[i] if (i, k) not in used]
    if missing: print('not in the game:', missing)
    if '-v' in sys.argv: print('still naming keys or the mouse:', *left, sep='\n   ')


if __name__ == '__main__':
    main()
