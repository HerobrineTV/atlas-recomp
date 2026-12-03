"""Reads textures from the game's BNTX files (in its layout archives) into Pillow images, for pictures made from your
own game files on your own PC (tools/port/game_icon.py). Nothing is written here.

    textures(data)             -> [{'name', 'format', 'width', 'height', 'block_height', 'offset', 'size'}, ...]
    image(data, tex)           -> PIL.Image (RGBA)

Formats: RGBA8 / BGRA8 (unorm, sRGB) and BC1-BC5, BC7 (Pillow decodes the blocks). The pixels are block linear
(the console's layout): deswizzled with tools/port/keyfont.py's GOB walk.
"""
import io
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import keyfont as K  # noqa: E402  (deswizzle)

# format type (high byte) -> (bytes per 4x4 block or per pixel, is a block format, DDS FourCC or DXGI format)
FORMATS = {
    0x0b: (4, False, None),          # R8G8B8A8
    0x0c: (4, False, None),          # B8G8R8A8
    0x1a: (8, True, b'DXT1'),        # BC1
    0x1b: (16, True, b'DXT3'),       # BC2
    0x1c: (16, True, b'DXT5'),       # BC3
    0x1d: (8, True, b'ATI1'),        # BC4
    0x1e: (16, True, b'ATI2'),       # BC5
    0x20: (16, True, 98),            # BC7 (DXGI_FORMAT_BC7_UNORM, through a DX10 header)
}


def textures(data):
    assert data[:4] == b'BNTX', 'not a BNTX file'
    nx = data.find(b'NX  ')
    count = struct.unpack_from('<I', data, nx + 4)[0]
    infos = struct.unpack_from('<Q', data, nx + 8)[0]
    out = []
    for i in range(count):
        p = struct.unpack_from('<Q', data, infos + i * 8)[0]
        assert data[p:p + 4] == b'BRTI'
        fmt = struct.unpack_from('<I', data, p + 0x1c)[0]
        w, h = struct.unpack_from('<II', data, p + 0x24)
        layout = struct.unpack_from('<I', data, p + 0x34)[0]
        size = struct.unpack_from('<I', data, p + 0x50)[0]
        name_at, _, mips_at = struct.unpack_from('<QQQ', data, p + 0x60)
        n = struct.unpack_from('<H', data, name_at)[0]
        name = data[name_at + 2:name_at + 2 + n].decode('utf8', 'replace')
        off = struct.unpack_from('<Q', data, mips_at)[0]
        out.append({'name': name, 'format': fmt, 'width': w, 'height': h, 'block_height': 1 << (layout & 7),
                    'offset': off, 'size': size})
    return out


def _dds(fourcc, w, h, payload):
    """A minimal DDS file around block-compressed pixels (Pillow's DDS reader decodes them)."""
    flags = 0x1 | 0x2 | 0x4 | 0x1000
    if isinstance(fourcc, int):
        pf = struct.pack('<II4s5I', 32, 0x4, b'DX10', 0, 0, 0, 0, 0)
        ext = struct.pack('<5I', fourcc, 3, 0, 1, 0)
    else:
        pf = struct.pack('<II4s5I', 32, 0x4, fourcc, 0, 0, 0, 0, 0)
        ext = b''
    head = struct.pack('<7I', 124, flags, h, w, len(payload), 0, 1) + bytes(44) + pf + struct.pack('<5I', 0x1000, 0, 0, 0, 0)
    return b'DDS ' + head + ext + payload


def image(data, tex):
    from PIL import Image
    kind = tex['format'] >> 8
    if kind not in FORMATS:
        raise ValueError('texture %s: format 0x%x is not read here' % (tex['name'], tex['format']))
    bpe, block, fourcc = FORMATS[kind]
    w, h = tex['width'], tex['height']
    ew, eh = ((w + 3) // 4, (h + 3) // 4) if block else (w, h)
    row = ew * bpe
    padded_row = (row + 15) // 16 * 16
    raw = data[tex['offset']:tex['offset'] + tex['size']]
    lin = K.deswizzle(raw.ljust(max(len(raw), 1), b'\0'), padded_row, eh, tex['block_height'])
    lin = b''.join(lin[y * padded_row:y * padded_row + row] for y in range(eh))
    if not block:
        img = Image.frombytes('RGBA', (w, h), lin)
        if kind == 0x0c:
            b, g, r, a = img.split()
            img = Image.merge('RGBA', (r, g, b, a))
        return img
    return Image.open(io.BytesIO(_dds(fourcc, ew * 4, eh * 4, lin))).convert('RGBA').crop((0, 0, w, h))
