# Видимая модель (DFF) из gta3.img: вершины и треугольники — чтобы видеть, как объект выглядит в игре,
# а не только его коллизию. RenderWare: Clump(0x10) → GeometryList(0x1A) → Geometry(0x0F) → Struct(0x01).
import struct, os, sys
H = os.path.dirname(os.path.abspath(__file__))
IMG = os.path.join(H, '..', 'gamedata', 'texdb', 'gta3.img')
_dir = None
def directory():
    global _dir
    if _dir is None:
        f = open(IMG, 'rb'); h = f.read(8); n = struct.unpack('<I', h[4:8])[0]
        _dir = {}
        for _ in range(n):
            off, sz, sz2, nm = struct.unpack('<IHH24s', f.read(32))
            _dir[nm.split(b'\0')[0].decode(errors='ignore').lower()] = (off, sz or sz2)
    return _dir
def raw(name):
    d = directory().get(name.lower())
    if not d: return None
    f = open(IMG, 'rb'); f.seek(d[0] * 2048); return f.read(d[1] * 2048)
def chunks(b, p, end):
    while p + 12 <= end:
        t, s, v = struct.unpack_from('<III', b, p)
        yield t, p + 12, min(p + 12 + s, end), v
        p += 12 + s
def geometry(b, p, end, ver):
    # первый вложенный Struct — данные геометрии
    for t, cp, ce, v in chunks(b, p, end):
        if t != 1: continue
        flags, ntex, native, ntri, nv, nmorph = struct.unpack_from('<HBBIII', b, cp)
        q = cp + 16
        if ver < 0x34000: q += 12
        if native: return None
        if flags & 8: q += 4 * nv
        nt = ntex if ntex else (2 if flags & 0x80 else (1 if flags & 4 else 0))
        q += nt * 8 * nv
        tris = []
        for i in range(ntri):
            a1, a0, mat, a2 = struct.unpack_from('<HHHH', b, q + i * 8); tris.append((a0, a1, a2))
        q += ntri * 8
        q += 16                                         # сфера
        hasv, hasn = struct.unpack_from('<II', b, q); q += 8
        verts = [struct.unpack_from('<fff', b, q + i * 12) for i in range(nv)] if hasv else []
        return verts, tris
    return None
def model(name):
    """Все геометрии модели (части) в её осях: список (verts, tris)."""
    b = raw(name + '.dff')
    if not b: return []
    out = []
    def walk(p, end):
        for t, cp, ce, v in chunks(b, p, end):
            ver = ((v >> 14) & 0x3FF00) + 0x30000 | ((v >> 16) & 0x3F) if v & 0xFFFF0000 else v << 8
            if t in (0x10, 0x1A): walk(cp, ce)
            elif t == 0x0F:
                g = geometry(b, cp, ce, ver)
                if g and g[0]: out.append(g)
    walk(0, len(b))
    return out
def native(name):
    """Мобильный DFF: вершины в Native Data PLG (0x510, шаг 24, координаты float3), полосы треугольников в Bin Mesh (0x50E, uint16)."""
    b = raw(name + '.dff')
    if not b: return []
    out = []
    pos = 0
    while True:
        i = b.find(struct.pack('<I', 0x50E), pos)
        if i < 0: break
        bs = struct.unpack_from('<I', b, i + 4)[0]
        j = b.find(struct.pack('<I', 0x510), i)
        if j < 0: break
        size = struct.unpack_from('<I', b, j + 4)[0]; p = j + 12
        na = struct.unpack_from('<I', b, p)[0]
        if na < 1 or na > 8: pos = i + 4; continue
        attrs = [struct.unpack_from('<6I', b, p + 4 + k * 24) for k in range(na)]
        stride = attrs[0][4]; q = p + 4 + na * 24
        nv = (size - 4 - na * 24) // stride
        V = [struct.unpack_from('<3f', b, q + k * stride) for k in range(nv)]
        fl, nm, tot = struct.unpack_from('<III', b, i + 12); r = i + 24
        T = []
        for m in range(nm):
            n, mat = struct.unpack_from('<II', b, r); r += 8
            idx = struct.unpack_from('<%dH' % n, b, r); r += 2 * n
            if fl == 1:
                for k in range(n - 2):
                    a, c, d = idx[k], idx[k + 1], idx[k + 2]
                    if a != c and c != d and a != d: T.append((a, c, d))
            else:
                for k in range(0, n - 2, 3): T.append(idx[k:k + 3])
        out.append((V, T))
        pos = j + 12 + size
    return out
def tris(name):
    import numpy as np
    res = []
    # Мобильные DFF: число вершин брать из заголовка геометрии (mdl.py). native() считает его по размеру блока
    # Native Data — тот в мобильных файлах занижен, и терялись треугольники (у штаба 647 из 830, у плиты лифта 4 из 16).
    try:
        import mdl
        r = mdl.load(name)
        if r and r['geoms']:
            used = sorted(set(gi for fr, gi in r['atomics'])) or list(range(len(r['geoms'])))
            for gi in used:
                if gi >= len(r['geoms']): continue
                g = r['geoms'][gi]; V = np.array(g['V'], float)
                for mat, T in g['tris']:                     # треугольники по материалам: (номер материала, массив N×3)
                    for a_, b_, c in T:
                        if max(a_, b_, c) < len(V): res.append([V[a_], V[b_], V[c]])
            if res: return np.array(res, float)
    except Exception:
        res = []
    try: parts = model(name) or native(name)
    except Exception: parts = []
    for verts, tr in parts:
        V = np.array(verts, float)
        for a, b_, c in tr:
            if max(a, b_, c) < len(V): res.append([V[a], V[b_], V[c]])
    return np.array(res, float) if res else np.zeros((0, 3, 3))
if __name__ == '__main__':
    for n in sys.argv[1:]:
        m = model(n); print(n, 'частей', len(m), 'вершин', sum(len(v) for v, t in m), 'треугольников', sum(len(t) for v, t in m))
