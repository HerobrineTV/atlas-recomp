"""Read and edit a Super Mario Odyssey game file (userdata/save/FileN.bin) for the launcher's save editor.

A game file is a 16-byte header and a little-endian BYML (version 3) document (tools/dev/save_warp.py):
    0x00  CRC-32 of every byte after the first four
    0x04  version, ...
    0x0c  size of the BYML data
    0x10  the BYML: "YB", version, key table offset, string table offset, root offset (offsets from the BYML start)

The editor works in place: a value keeps its type and its slot, so the file's layout never changes.
    bool / int / uint / float      the 4-byte value in its slot
    int64 / uint64 / double        the 8 bytes its slot points to
    string                         the index of another string that is already in the file's string table
Every value has a path such as  GameProgressData/HomeShipStateNum  or  WorldInfo/3/ScenarioNo.
After editing, the CRC-32 in the header is computed again.
"""
import struct
import zlib

HDR = 0x10
T_STR, T_BIN, T_ARR, T_DICT, T_STRTAB = 0xA0, 0xA1, 0xC0, 0xC1, 0xC2
T_BOOL, T_INT, T_FLOAT, T_UINT, T_INT64, T_UINT64, T_DOUBLE, T_NULL = 0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xFF
TYPE_NAMES = {T_STR: 'string', T_BIN: 'binary', T_ARR: 'array', T_DICT: 'dict', T_BOOL: 'bool', T_INT: 'int',
              T_FLOAT: 'float', T_UINT: 'uint', T_INT64: 'int64', T_UINT64: 'uint64', T_DOUBLE: 'double', T_NULL: 'null'}


class SaveError(Exception):
    pass


class GameFile:
    def __init__(self, data: bytes):
        if len(data) < HDR + 16 or data[HDR:HDR + 2] != b'YB':
            raise SaveError('no Super Mario Odyssey game file (no little-endian BYML after the 16-byte header)')
        self.d = bytearray(data)
        b = HDR
        self.version = struct.unpack_from('<H', self.d, b + 2)[0]
        self.keys = self._strtab(struct.unpack_from('<I', self.d, b + 4)[0])
        self.strs = self._strtab(struct.unpack_from('<I', self.d, b + 8)[0])
        self.root = struct.unpack_from('<I', self.d, b + 12)[0]

    # ---- reading
    def _strtab(self, off):
        if not off:
            return []
        a = HDR + off
        n = struct.unpack_from('<I', self.d, a)[0] >> 8
        offs = struct.unpack_from('<%dI' % (n + 1), self.d, a + 4)
        return [bytes(self.d[a + offs[i]:self.d.index(b'\0', a + offs[i])]).decode('utf-8', 'replace') for i in range(n)]

    def crc_ok(self):
        return struct.unpack_from('<I', self.d, 0)[0] == zlib.crc32(bytes(self.d[4:])) & 0xFFFFFFFF

    def _value(self, t, pos):
        """(python value, editable) of the slot at file position pos holding type t."""
        d = self.d
        if t == T_BOOL:
            return bool(struct.unpack_from('<I', d, pos)[0]), True
        if t == T_INT:
            return struct.unpack_from('<i', d, pos)[0], True
        if t == T_UINT:
            return struct.unpack_from('<I', d, pos)[0], True
        if t == T_FLOAT:
            return round(struct.unpack_from('<f', d, pos)[0], 6), True
        if t in (T_INT64, T_UINT64, T_DOUBLE):
            o = HDR + struct.unpack_from('<I', d, pos)[0]
            return struct.unpack_from({T_INT64: '<q', T_UINT64: '<Q', T_DOUBLE: '<d'}[t], d, o)[0], True
        if t == T_STR:
            i = struct.unpack_from('<I', d, pos)[0]
            return (self.strs[i] if i < len(self.strs) else ''), True
        if t == T_NULL:
            return None, False
        return None, False

    def _children(self, t, off):
        """[(name, type, slot position)] of the array or dictionary node at BYML offset off."""
        d, a, out = self.d, HDR + off, []
        if t == T_ARR:
            n = struct.unpack_from('<I', d, a)[0] >> 8
            types = d[a + 4:a + 4 + n]
            vals = a + 4 + ((n + 3) & ~3)
            for i in range(n):
                out.append((str(i), types[i], vals + 4 * i))
        elif t == T_DICT:
            n = struct.unpack_from('<I', d, a)[0] >> 8
            for i in range(n):
                e = a + 4 + 8 * i
                k = struct.unpack_from('<I', d, e)[0] & 0xFFFFFF
                out.append((self.keys[k] if k < len(self.keys) else '?%d' % k, d[e + 3], e + 4))
        return out

    def tree(self, max_items=20000):
        """The whole document as nested dicts for the editor: {name, path, type, value?, editable?, children?}."""
        count = [0]
        rt = self.d[HDR + self.root]

        def walk(name, path, t, pos, off=None, depth=0):
            count[0] += 1
            node = {'name': name, 'path': path, 'type': TYPE_NAMES.get(t, hex(t))}
            if t in (T_ARR, T_DICT):
                o = off if off is not None else struct.unpack_from('<I', self.d, pos)[0]
                kids = self._children(t, o)
                node['count'] = len(kids)
                if depth < 12 and count[0] < max_items:
                    node['children'] = [walk(k, (path + '/' if path else '') + k, kt, kp, None, depth + 1) for k, kt, kp in kids]
                return node
            v, ed = self._value(t, pos)
            node['value'] = v
            node['editable'] = ed
            return node
        return walk('', '', rt, None, self.root)

    def _find(self, path):
        """(type, slot position) of the value at path."""
        t, off, pos = self.d[HDR + self.root], self.root, None
        for part in [p for p in path.split('/') if p != '']:
            if t not in (T_ARR, T_DICT):
                raise SaveError('%s: %s is not a list or a group' % (path, part))
            o = off if pos is None else struct.unpack_from('<I', self.d, pos)[0]
            for k, kt, kp in self._children(t, o):
                if k == part:
                    t, pos, off = kt, kp, None
                    break
            else:
                raise SaveError('%s: no entry %s' % (path, part))
        if pos is None:
            raise SaveError('the root cannot be set')
        return t, pos

    def get(self, path, default=None):
        try:
            t, pos = self._find(path)
        except SaveError:
            return default
        return self._value(t, pos)[0]

    # ---- writing (in place)
    def set(self, path, value):
        t, pos = self._find(path)
        d = self.d
        try:
            if t == T_BOOL:
                v = value if isinstance(value, bool) else str(value).lower() in ('1', 'true', 'on', 'yes', 'ja')
                struct.pack_into('<I', d, pos, 1 if v else 0)
            elif t == T_INT:
                struct.pack_into('<i', d, pos, max(-2**31, min(2**31 - 1, int(value))))
            elif t == T_UINT:
                struct.pack_into('<I', d, pos, max(0, min(2**32 - 1, int(value))))
            elif t == T_FLOAT:
                struct.pack_into('<f', d, pos, float(value))
            elif t in (T_INT64, T_UINT64, T_DOUBLE):
                o = HDR + struct.unpack_from('<I', d, pos)[0]
                if t == T_DOUBLE:
                    struct.pack_into('<d', d, o, float(value))
                elif t == T_INT64:
                    struct.pack_into('<q', d, o, int(value))
                else:
                    struct.pack_into('<Q', d, o, max(0, int(value)))
            elif t == T_STR:
                s = str(value)
                if s not in self.strs:
                    raise SaveError('%s: "%s" is not one of the texts this file already has' % (path, s))
                struct.pack_into('<I', d, pos, self.strs.index(s))
            else:
                raise SaveError('%s: a %s cannot be edited' % (path, TYPE_NAMES.get(t, hex(t))))
        except (ValueError, TypeError) as e:
            raise SaveError('%s: %s' % (path, e))

    def data(self):
        struct.pack_into('<I', self.d, 0, zlib.crc32(bytes(self.d[4:])) & 0xFFFFFFFF)
        return bytes(self.d)


# Common.bin (the save's shared part) keeps the language the game chose when the save was made, as the folder name of
# LocalizedData (0x18, 32 bytes, NUL padded), and the game goes on using it whatever the system language says. Same header
# and CRC-32 rule as the game files.
GAME_LANG_FOLDER = {'en-US': 'USen', 'en-GB': 'EUen', 'de': 'EUde', 'fr': 'EUfr', 'fr-CA': 'USfr', 'es': 'EUes', 'es-419': 'USes',
                    'it': 'EUit', 'nl': 'EUnl', 'ru': 'EUru', 'ja': 'JPja', 'zh-Hans': 'CNzh', 'zh-Hant': 'TWzh'}


def common_language(path):
    d = open(path, 'rb').read()
    return d[0x18:0x38].split(b'\0')[0].decode('ascii', 'replace') if len(d) >= 0x38 else None


def set_common_language(path, code):
    """Sets the language of Common.bin to a game language code (en-US, de, ...). Returns the old folder name, or None when
    nothing had to change."""
    folder = GAME_LANG_FOLDER.get(code)
    if not folder:
        return None
    d = bytearray(open(path, 'rb').read())
    if len(d) < 0x38 or struct.unpack_from('<I', d, 0)[0] != zlib.crc32(bytes(d[4:])) & 0xFFFFFFFF:
        raise SaveError('Common.bin is not in the expected format')
    old = d[0x18:0x38].split(b'\0')[0].decode('ascii', 'replace')
    if old == folder:
        return None
    d[0x18:0x38] = folder.encode('ascii').ljust(32, b'\0')
    struct.pack_into('<I', d, 0, zlib.crc32(bytes(d[4:])) & 0xFFFFFFFF)
    with open(path + '.tmp', 'wb') as f:
        f.write(d)
    import os
    os.replace(path + '.tmp', path)
    return old


if __name__ == '__main__':          # python smo_save.py <FileN.bin> [path]   : print the tree or one value
    import json
    import sys
    g = GameFile(open(sys.argv[1], 'rb').read())
    if len(sys.argv) > 2:
        print(json.dumps(g.get(sys.argv[2]), ensure_ascii=False))
    else:
        def show(n, ind=0):
            if 'children' in n:
                print('  ' * ind + '%s [%s, %d]' % (n['name'] or '/', n['type'], n['count']))
                for c in n['children']:
                    show(c, ind + 1)
            else:
                print('  ' * ind + '%s = %r (%s)' % (n['name'], n.get('value'), n['type']))
        print('crc ok:', g.crc_ok())
        show(g.tree())
