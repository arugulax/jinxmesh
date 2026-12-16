"""pack_pmtiles.py <tile folder z/x/y.pbf> <out.pmtiles>: packs Mapbox vector tiles into a PMTiles v3 archive
(one root directory, no compression of the directory, tiles as they are). For tests and small regions."""
import os, sys, struct, gzip

def tile_id(z, x, y):
    acc = sum(4 ** i for i in range(z))
    n = 2 ** z
    d = 0
    s = n // 2
    while s > 0:
        rx = 1 if x & s else 0
        ry = 1 if y & s else 0
        d += s * s * ((3 * rx) ^ ry)
        if ry == 0:
            if rx == 1:
                x, y = s - 1 - x, s - 1 - y
            x, y = y, x
        s //= 2
    return acc + d

def varint(v):
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)

def main(src, dst):
    tiles = []
    for z in os.listdir(src):
        for x in os.listdir(os.path.join(src, z)):
            for name in os.listdir(os.path.join(src, z, x)):
                y = int(name.split('.')[0])
                tiles.append((tile_id(int(z), int(x), y), int(z), int(x), y, os.path.join(src, z, x, name)))
    tiles.sort()
    data = bytearray()
    entries = []
    gz = None
    for tid, z, x, y, path in tiles:
        b = open(path, 'rb').read()
        isgz = b[:2] == b'\x1f\x8b'
        gz = isgz if gz is None else gz
        if isgz != gz:
            b = gzip.decompress(b) if isgz else b
        entries.append((tid, len(data), len(b)))
        data += b
    d = bytearray(varint(len(entries)))
    last = 0
    for tid, _, _ in entries:
        d += varint(tid - last); last = tid
    for _ in entries:
        d += varint(1)
    for _, _, ln in entries:
        d += varint(ln)
    for i, (_, off, ln) in enumerate(entries):
        d += varint(0 if i and off == entries[i - 1][1] + entries[i - 1][2] else off + 1)
    zs = [t[1] for t in tiles]
    import math
    def lon(x, z): return x / 2 ** z * 360 - 180
    def lat(y, z): return math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * y / 2 ** z))))
    zmax = max(zs)
    fine = [t for t in tiles if t[1] == zmax]
    w = min(lon(t[2], zmax) for t in fine); e = max(lon(t[2] + 1, zmax) for t in fine)
    n = max(lat(t[3], zmax) for t in fine); s = min(lat(t[3] + 1, zmax) for t in fine)
    root_off = 127
    meta = b'{}'
    meta_off = root_off + len(d)
    data_off = meta_off + len(meta)
    h = bytearray(b'PMTiles' + bytes([3]))
    h += struct.pack('<QQQQQQQQ', root_off, len(d), meta_off, len(meta), data_off, 0, data_off, len(data))
    h += struct.pack('<QQQ', len(entries), len(entries), len(entries))
    h += bytes([1, 1, 2 if gz else 1, 1, min(zs), zmax])
    e7 = lambda v: int(round(v * 1e7))
    h += struct.pack('<iiii', e7(w), e7(s), e7(e), e7(n))
    h += bytes([zmax]) + struct.pack('<ii', e7((w + e) / 2), e7((s + n) / 2))
    assert len(h) == 127, len(h)
    open(dst, 'wb').write(bytes(h) + bytes(d) + meta + bytes(data))
    print(dst, len(entries), 'tiles', len(h) + len(d) + len(data), 'bytes', 'zoom', min(zs), zmax)

main(sys.argv[1], sys.argv[2])
