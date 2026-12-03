"""Keycap icons for the game's button prompts (PC port).

    python tools/port/keycaps.py cut <sheet.png> <label,label,...> [--out launcher/web/img/keycaps]

The keycap pictures are made with ChatGPT (project rule: every picture comes from there): white keys with a black label
on a black background, several to a sheet. `cut` finds the keys on a sheet (the white areas), sorts them in reading
order and saves each one as <out>/<label>.png: a single-channel picture (white = the key, black = the label and the
space around it), cropped to the key and padded to a square. Labels are the key names of controllers.ini (A, F5, SPACE,
MOUSE1, ...). Nothing is drawn here; the pictures are only cut, scaled and converted to one channel.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def components(mask):
    """Bounding boxes of the 4-connected white areas (holes, i.e. the black labels, belong to their key)."""
    h, w = mask.shape
    seen = np.zeros_like(mask, dtype=bool)
    boxes = []
    for y0 in range(0, h, 2):
        row = mask[y0]
        for x0 in np.nonzero(row & ~seen[y0])[0]:
            if seen[y0, x0]:
                continue
            stack = [(y0, x0)]
            seen[y0, x0] = True
            x1 = x2 = x0
            y1 = y2 = y0
            n = 0
            while stack:
                y, x = stack.pop()
                n += 1
                x1, x2, y1, y2 = min(x1, x), max(x2, x), min(y1, y), max(y2, y)
                for yy, xx in ((y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)):
                    if 0 <= yy < h and 0 <= xx < w and mask[yy, xx] and not seen[yy, xx]:
                        seen[yy, xx] = True
                        stack.append((yy, xx))
            if n > 400:
                boxes.append((x1, y1, x2 + 1, y2 + 1))
    return boxes


def cut(sheet, labels, out, size=128):
    im = Image.open(sheet).convert('L')
    a = np.asarray(im)
    boxes = components(a > 128)
    gap = 12                       # parts closer than this are one key (a mouse: body and buttons split by black lines)
    merged = True
    while merged:
        merged = False
        for i in range(len(boxes)):
            for j in range(i + 1, len(boxes)):
                a_, b_ = boxes[i], boxes[j]
                if a_[0] - gap < b_[2] and b_[0] - gap < a_[2] and a_[1] - gap < b_[3] and b_[1] - gap < a_[3]:
                    boxes[i] = (min(a_[0], b_[0]), min(a_[1], b_[1]), max(a_[2], b_[2]), max(a_[3], b_[3]))
                    del boxes[j]
                    merged = True
                    break
            if merged:
                break
    if len(boxes) != len(labels):
        raise SystemExit('%s: %d keys found, %d labels given' % (sheet, len(boxes), len(labels)))
    hs = sorted(b[3] - b[1] for b in boxes)
    row_h = hs[len(hs) // 2]
    boxes.sort(key=lambda b: (round(((b[1] + b[3]) / 2) / row_h), b[0]))      # rows, then left to right
    os.makedirs(out, exist_ok=True)
    for lab, (x1, y1, x2, y2) in zip(labels, boxes):
        key = im.crop((x1, y1, x2, y2))
        side = max(key.size)
        sq = Image.new('L', (side, side), 0)
        sq.paste(key, ((side - key.size[0]) // 2, (side - key.size[1]) // 2))
        sq.resize((size, size), Image.LANCZOS).save(os.path.join(out, lab.upper() + '.png'))
    print('%s: %d keys -> %s' % (os.path.basename(sheet), len(labels), out))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    c = sub.add_parser('cut')
    c.add_argument('sheet')
    c.add_argument('labels')
    c.add_argument('--out', default=os.path.join(REPO, 'launcher', 'web', 'img', 'keycaps'))
    a = ap.parse_args()
    if a.cmd == 'cut':
        cut(a.sheet, [x.strip() for x in a.labels.split(',') if x.strip()], a.out)


if __name__ == '__main__':
    sys.exit(main())
