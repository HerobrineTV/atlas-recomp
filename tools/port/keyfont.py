"""The game's button prompts with the player's keyboard keys (PC port).

    python tools/port/keyfont.py build --romfs build/romfs --lang USen --out <folder> [--controllers build/config/controllers.ini]
    python tools/port/keyfont.py test  --romfs build/romfs --lang USen --out <folder>      (every button glyph a different letter)

The prompts ("(A) Confirm", "(B) Jump") are glyphs of the font DeviceFont80 in LocalizedData/<lang>/LayoutData/
FontData.szs: one BC4 sheet (single channel, the layout tints it), cells of 80 x 84, stored upside down in the console's
block-linear layout, inside a BNTX texture embedded in the font. `build` writes <out>/LocalizedData/<lang>/LayoutData/FontData.szs, a copy of the game's file in
which the glyphs of the controller buttons show the keycap of the key bound to that button in controllers.ini
([keyboard]); the keycap pictures are launcher/web/img/keycaps/<KEY>.png (tools/port/keycaps.py, made with ChatGPT).
The archive keeps its layout: the sheet is encoded again to the same size and written over the old bytes; the result is
stored as Yaz0 without compression. Everything is derived from the user's own game files and stays under build/.
"""
import argparse
import os
import re
import struct
import sys

import numpy as np
from PIL import Image

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KEYCAPS = os.path.join(REPO, 'launcher', 'web', 'img', 'keycaps')

# Pro Controller button -> the DeviceFont80 characters that show it (read off the sheet: the button glyphs, and the
# "position" glyphs of the four face buttons, right = A, bottom = B, left = Y, top = X)
BUTTON_CODES = {'A': [0xe0e0, 0xe0ab], 'B': [0xe0e1, 0xe0ac], 'X': [0xe0e2, 0xe0ae], 'Y': [0xe0e3, 0xe0ad],
                'L': [0xe0e4], 'R': [0xe0e5], 'ZL': [0xe0e6], 'ZR': [0xe0e7], 'UP': [0xe0eb], 'DOWN': [0xe0ec],
                'LEFT': [0xe0ed], 'RIGHT': [0xe0ee], 'PLUS': [0xe0ef], 'MINUS': [0xe0f0], 'STICK_L': [0xe104, 0xe103],
                'STICK_R': [0xe105]}
LSTICK_CODES = [0xe100, 0xe101]          # the left stick: the movement keys (W over A S D)
LSTICK_UD_CODES = [0xe0c1, 0xe0c0]       # the (left) stick up / down
RSTICK_CODES = [0xe102, 0xe0c2]          # the right stick: the mouse, when it turns the camera


# ---------------------------------------------------------------- containers
def yaz0_decode(d):
    if d[:4] != b'Yaz0':
        return d
    size = struct.unpack_from('>I', d, 4)[0]
    out = bytearray()
    i = 16
    while len(out) < size:
        flags = d[i]; i += 1
        for b in range(8):
            if len(out) >= size:
                break
            if flags & (0x80 >> b):
                out.append(d[i]); i += 1
            else:
                b1, b2 = d[i], d[i + 1]; i += 2
                dist = ((b1 & 0x0f) << 8 | b2) + 1
                n = b1 >> 4
                if n == 0:
                    n = d[i] + 0x12; i += 1
                else:
                    n += 2
                for _ in range(n):
                    out.append(out[-dist])
    return bytes(out)


def yaz0_store(d, header=None):
    """Yaz0 that only holds literal bytes: valid for any Yaz0 reader, 1/8 larger than the data. `header`: the original
    file's first 16 bytes, whose alignment field (bytes 8..11) the game uses for the decompressed archive (a font's
    sheet must stay aligned)."""
    out = bytearray(b'Yaz0' + struct.pack('>I', len(d)) + (header[8:16] if header else bytes(8)))
    for i in range(0, len(d), 8):
        chunk = d[i:i + 8]
        out.append(0xff)
        out += chunk
    return bytes(out)


def sarc_files(d):
    doff = struct.unpack_from('<I', d, 12)[0]
    n = struct.unpack_from('<H', d, 0x14 + 6)[0]
    nodes = [struct.unpack_from('<IIII', d, 0x14 + 12 + i * 16) for i in range(n)]
    names = 0x14 + 12 + n * 16 + 8
    out = {}
    for h, attr, s, e in nodes:
        off = names + (attr & 0xffff) * 4
        out[d[off:d.index(b'\0', off)].decode()] = (doff + s, doff + e)
    return out


# ---------------------------------------------------------------- the sheet: block linear + BC4
def _gob_addrs(width_bytes, height, bh):
    """Byte offset in the swizzled data of every 16-byte run (row-major over (y, x/16))."""
    gobs_x = (width_bytes + 63) // 64
    ys = np.arange(height)[:, None]
    xs = np.arange(0, width_bytes, 16)[None, :]
    base = (ys // (8 * bh)) * 512 * bh * gobs_x + (xs // 64) * 512 * bh + ((ys % (8 * bh)) // 8) * 512
    x = xs % 64
    yy = ys % 8
    return base + (x // 32) * 256 + (yy // 2) * 64 + ((x % 32) // 16) * 32 + (yy % 2) * 16


def deswizzle(data, width_bytes, height, bh=16):
    addr = _gob_addrs(width_bytes, height, bh).ravel()
    src = np.frombuffer(data, dtype=np.uint8)
    idx = (addr[:, None] + np.arange(16)[None, :]).ravel()
    return src[idx].tobytes()


def swizzle(lin, width_bytes, height, base, bh=16):
    """lin back into the block-linear layout, over a copy of `base` (the stored sheet: it is padded past the image)"""
    addr = _gob_addrs(width_bytes, height, bh).ravel()
    out = np.frombuffer(base, dtype=np.uint8).copy()
    idx = (addr[:, None] + np.arange(16)[None, :]).ravel()
    out[idx] = np.frombuffer(lin, dtype=np.uint8)
    return out.tobytes()


def bc4_decode(lin, w, h):
    blocks = np.frombuffer(lin, dtype=np.uint8).reshape(-1, 8).astype(np.int32)
    a0, a1 = blocks[:, 0], blocks[:, 1]
    bits = np.zeros(len(blocks), dtype=np.uint64)
    for k in range(6):
        bits |= blocks[:, 2 + k].astype(np.uint64) << np.uint64(8 * k)
    pal = np.zeros((len(blocks), 8), dtype=np.int32)
    pal[:, 0], pal[:, 1] = a0, a1
    big = a0 > a1
    for i in range(6):
        pal[:, 2 + i] = np.where(big, ((6 - i) * a0 + (1 + i) * a1) // 7, 0)
    for i in range(4):
        pal[:, 2 + i] = np.where(big, pal[:, 2 + i], ((4 - i) * a0 + (1 + i) * a1) // 5)
    pal[:, 6] = np.where(big, pal[:, 6], 0)
    pal[:, 7] = np.where(big, pal[:, 7], 255)
    idx = ((bits[:, None] >> (np.arange(16, dtype=np.uint64) * np.uint64(3))[None, :]) & np.uint64(7)).astype(np.int64)
    px = np.take_along_axis(pal, idx, axis=1).reshape(h // 4, w // 4, 4, 4).transpose(0, 2, 1, 3).reshape(h, w)
    return px.astype(np.uint8)


def bc4_encode(img):
    h, w = img.shape
    blk = img.reshape(h // 4, 4, w // 4, 4).transpose(0, 2, 1, 3).reshape(-1, 16).astype(np.int32)
    hi, lo = blk.max(axis=1), blk.min(axis=1)
    same = hi == lo
    hi2 = np.where(same, np.minimum(hi + 1, 255), hi)
    lo2 = np.where(same & (hi == 255), 254, lo)
    hi2 = np.where(same & (hi == 255), 255, hi2)
    pal = np.zeros((len(blk), 8), dtype=np.int32)
    pal[:, 0], pal[:, 1] = hi2, lo2
    for i in range(6):
        pal[:, 2 + i] = ((6 - i) * hi2 + (1 + i) * lo2) // 7
    idx = np.abs(blk[:, :, None] - pal[:, None, :]).argmin(axis=2).astype(np.uint64)
    bits = np.zeros(len(blk), dtype=np.uint64)
    for k in range(16):
        bits |= idx[:, k] << np.uint64(3 * k)
    out = np.zeros((len(blk), 8), dtype=np.uint8)
    out[:, 0], out[:, 1] = hi2, lo2
    for k in range(6):
        out[:, 2 + k] = ((bits >> np.uint64(8 * k)) & np.uint64(0xff)).astype(np.uint8)
    return out.tobytes()


# ---------------------------------------------------------------- the font
class DeviceFont:
    def __init__(self, data):
        self.d = bytearray(data)
        i = self.d.find(b'TGLP')
        (self.sz, self.cw, self.ch, self.nsh, _, self.shsize, _, self.fmt, self.cols, self.rows, self.sw, self.shh,
         self.soff) = struct.unpack_from('<IBBBBIHHHHHHI', self.d, i + 4)
        if self.fmt != 12 or self.nsh != 1:
            raise SystemExit('DeviceFont80: unexpected sheet format %d / %d sheets' % (self.fmt, self.nsh))
        self.codes = {}
        j = self.d.find(b'CMAP')
        while j >= 0:
            meth = struct.unpack_from('<H', self.d, j + 16)[0]
            if meth == 2:
                n = struct.unpack_from('<I', self.d, j + 0x18)[0]
                for k in range(n):
                    c, g = struct.unpack_from('<IH', self.d, j + 0x1c + k * 8)
                    self.codes[c] = g
            j = self.d.find(b'CMAP', j + 4)
        # the sheet is an embedded BNTX (header, texture info, relocation table): only its data block (BRTD) is pixels
        brtd = self.d.find(b'BRTD', self.soff, self.soff + self.shsize)
        if brtd < 0:
            raise SystemExit('DeviceFont80: no BNTX data block in the sheet')
        self.px_off, self.px_size = brtd + 0x10, (self.sw // 4) * (self.shh // 4) * 8
        self.cwdh = self.d.find(b'CWDH')              # per glyph: left, glyph width, advance (one block, glyphs 0..n)
        raw = bytes(self.d[self.px_off:self.px_off + self.px_size])
        lin = deswizzle(raw, self.sw // 4 * 8, self.shh // 4)
        self.img = np.flipud(bc4_decode(lin, self.sw, self.shh)).copy()

    def cell(self, glyph):
        x = (glyph % self.cols) * (self.cw + 1)
        y = (glyph // self.cols) * (self.ch + 1)
        return x, y

    def set_width(self, glyph, width):
        """The game draws a glyph only as wide as CWDH says (the button circles are about 65 of the 80 pixels):
        a keycap gets its whole width, and one pixel of space on each side."""
        struct.pack_into('<bBB', self.d, self.cwdh + 16 + glyph * 3, 1, width, width + 2)

    def put_group(self, code, caps):
        """Several keycaps in one glyph: the first one centred on top, the others in a row under it."""
        g = self.codes[code]
        x, y = self.cell(g)
        self.img[y:y + self.ch, x:x + self.cw] = 0
        self.set_width(g, self.cw - 2)
        top, rest = caps[0], caps[1:]
        n = max(len(rest), 1)
        small = min((self.cw - 2) // n, (self.ch - 4) // 2)
        big = min(self.ch - 4 - small, self.cw - 4)
        k = np.asarray(top.convert('L').resize((big, big), Image.LANCZOS))
        self.img[y + 2:y + 2 + big, x + (self.cw - big) // 2:x + (self.cw - big) // 2 + big] = k
        x0 = x + (self.cw - small * len(rest)) // 2
        for i, c in enumerate(rest):
            k = np.asarray(c.convert('L').resize((small, small), Image.LANCZOS))
            self.img[y + 2 + big:y + 2 + big + small, x0 + i * small:x0 + (i + 1) * small] = k

    def put(self, code, keycap):
        """The keycap (a single-channel picture) into the glyph of character `code`, centred, as big as the cell allows."""
        g = self.codes[code]
        x, y = self.cell(g)
        side = min(self.cw, self.ch) - 2
        im = keycap.convert('L')
        bb = im.point(lambda v: 255 if v > 40 else 0).getbbox()
        if bb:
            im = im.crop(bb)                              # its own size: a mouse is narrow, a key square
        w = max(8, min(side, round(im.size[0] * side / im.size[1])))
        k = np.asarray(im.resize((w, side), Image.LANCZOS))
        self.img[y:y + self.ch, x:x + self.cw] = 0
        oy = y + (self.ch - side) // 2
        self.img[oy:oy + side, x:x + w] = k              # from the cell's left edge: the glyph starts there
        self.set_width(g, w)

    def share_widths(self, orig):
        """Every glyph that differs from `orig` (the same font as the game has it) gets a width that holds both pictures,
        each in its middle. Returns the sheet of `orig` moved the same way: the two can be exchanged without a new layout."""
        other = orig.img.copy()
        for g in sorted(set(self.codes.values())):
            at = self.cwdh + 16 + g * 3
            x, y = self.cell(g)
            mine, its = self.img[y:y + self.ch, x:x + self.cw].copy(), orig.img[y:y + self.ch, x:x + self.cw].copy()
            if self.d[at:at + 3] == orig.d[at:at + 3] and (mine == its).all():
                continue
            a, b = self.d[at + 1], orig.d[at + 1]           # the widths drawn
            w = max(a, b)
            for img, pic, n in ((self.img, mine, a), (other, its, b)):
                img[y:y + self.ch, x:x + self.cw] = 0
                img[y:y + self.ch, x + (w - n) // 2:x + (w - n) // 2 + n] = pic[:, :n]
            self.set_width(g, w)
        return other

    def data(self):
        enc = bc4_encode(np.flipud(self.img))
        sw = swizzle(enc, self.sw // 4 * 8, self.shh // 4, bytes(self.d[self.px_off:self.px_off + self.px_size]))
        self.d[self.px_off:self.px_off + self.px_size] = sw
        return bytes(self.d)


def ini_keyboard(path):
    keys, sect = {}, ''
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.split(';')[0].split('#')[0].strip()
        m = re.match(r'\[(.+)\]$', line)
        if m:
            sect = m.group(1).strip().lower()
        elif sect == 'keyboard' and '=' in line:
            k, v = [x.strip() for x in line.split('=', 1)]
            keys[k.upper()] = v.upper()
    return keys


def ini_section(path, name):
    vals, sect = {}, ''
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.split(';')[0].split('#')[0].strip()
        m = re.match(r'\[(.+)\]$', line)
        if m:
            sect = m.group(1).strip().lower()
        elif sect == name and '=' in line:
            k, v = [x.strip() for x in line.split('=', 1)]
            vals[k.lower()] = v.lower()
    return vals


def apply_bindings(font, controllers):
    """Every button glyph whose button has a key in [keyboard] shows that key. Returns how many glyphs changed."""
    keys = ini_keyboard(controllers) if os.path.isfile(controllers) else {}
    defaults = {'A': 'SPACE', 'B': 'Q', 'X': 'MOUSE2', 'Y': 'MOUSE1', 'L': 'R', 'R': 'F', 'ZL': 'SHIFT', 'ZR': 'CTRL',
                'PLUS': 'ESC', 'MINUS': 'TAB', 'STICK_R': 'MOUSE3', 'LEFT': 'LEFT', 'UP': 'UP', 'RIGHT': 'RIGHT',
                'DOWN': 'DOWN', 'LSTICK_UP': 'W', 'LSTICK_LEFT': 'A', 'LSTICK_DOWN': 'S', 'LSTICK_RIGHT': 'D'}
    for k, v in defaults.items():                       # what nnpad_sdl.c uses when the line is missing
        keys.setdefault(k, v)

    def cap(btn):
        k = keys.get(btn, '')
        return keycap(k) if k and k != 'NONE' else None
    n = 0
    for btn, codes in BUTTON_CODES.items():
        c = cap(btn)
        for code in codes:
            if c is not None and code in font.codes:
                font.put(code, c)
                n += 1
    move = [cap('LSTICK_UP'), cap('LSTICK_LEFT'), cap('LSTICK_DOWN'), cap('LSTICK_RIGHT')]
    if all(move):
        for code in LSTICK_CODES:
            if code in font.codes:
                font.put_group(code, move)
                n += 1
        for code in LSTICK_UD_CODES:
            if code in font.codes:
                font.put_group(code, [move[0], move[2]])
                n += 1
    mouse = ini_section(controllers, 'mouse').get('camera', 'on') if os.path.isfile(controllers) else 'on'
    if mouse == 'on' and keycap('MOUSE3') is not None:
        for code in RSTICK_CODES:
            if code in font.codes:
                font.put(code, keycap('MOUSE3'))
                n += 1
    return n


def keycap(name):
    p = os.path.join(KEYCAPS, name.upper() + '.png')
    return Image.open(p) if os.path.isfile(p) else None


def write_keycaps(out):
    """<out>/keycaps.bin for runtime/prompts.c: every keycap picture, 'AKC1', count, size, then name[16] and size x size grey
    bytes each. The font has only the keys bound to the controller's buttons; the game modes show others too."""
    names, size = sorted(n[:-4] for n in os.listdir(KEYCAPS) if n.endswith('.png')), 64
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'keycaps.bin'), 'wb') as f:
        f.write(b'AKC1' + struct.pack('<II', len(names), size))
        for n in names:
            f.write(n.encode('ascii')[:15].ljust(16, b'\0') + keycap(n).convert('L').resize((size, size), Image.LANCZOS).tobytes())


def write_pair(romfs, lang, out, font):
    """write(), and <out>/prompts.bin for runtime/prompts.c: 'APF1', the font's size, offset and size of its pixels, the font with
    the keys, the pixels with the controller's buttons."""
    other = font.share_widths(load(romfs, lang))
    dst = write(romfs, lang, out, font)
    keys, img = font.data(), font.img
    font.img = other
    buttons = font.data()[font.px_off:font.px_off + font.px_size]
    font.img = img
    with open(os.path.join(out, 'prompts.bin'), 'wb') as f:
        f.write(b'APF1' + struct.pack('<III', len(keys), font.px_off, font.px_size) + keys + buttons)
    write_keycaps(out)
    return dst


def write(romfs, lang, out, font):
    src = os.path.join(romfs, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    orig = open(src, 'rb').read()
    arc = bytearray(yaz0_decode(orig))
    s, e = sarc_files(bytes(arc))['DeviceFont80.bffnt']
    new = font.data()
    assert len(new) == e - s
    arc[s:e] = new
    dst = os.path.join(out, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.lexists(dst):
        os.remove(dst)          # the overlay holds hard links to the game's own files: never write through one
    open(dst, 'wb').write(yaz0_store(bytes(arc), orig[:16]))
    return dst


def load(romfs, lang):
    src = os.path.join(romfs, 'LocalizedData', lang, 'LayoutData', 'FontData.szs')
    d = yaz0_decode(open(src, 'rb').read())
    s, e = sarc_files(d)['DeviceFont80.bffnt']
    return DeviceFont(d[s:e])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('cmd', choices=['build', 'test'])
    ap.add_argument('--romfs', default=os.path.join(REPO, 'build', 'romfs'))
    ap.add_argument('--lang', default='USen')
    ap.add_argument('--out', required=True)
    ap.add_argument('--controllers', default=os.path.join(REPO, 'build', 'config', 'controllers.ini'))
    a = ap.parse_args()
    font = load(a.romfs, a.lang)
    if a.cmd == 'test':
        labels = [chr(ord('A') + i) for i in range(24)] + ['Y', 'Z'] + [str(i) for i in range(10)] + ['F1', 'F2', 'F3']
        for (code, g), lab in zip(sorted(font.codes.items()), labels):
            font.put(code, keycap(lab))
            print('%04x glyph %2d -> %s' % (code, g, lab))
    else:
        print('button glyphs replaced: %d' % apply_bindings(font, a.controllers))
    print(write_pair(a.romfs, a.lang, a.out, font) if a.cmd == 'build' else write(a.romfs, a.lang, a.out, font))


if __name__ == '__main__':
    sys.exit(main())
