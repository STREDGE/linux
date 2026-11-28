# Полный разбор мобильного DFF: кадры (имена), геометрии (вершины, UV, цвет, треугольники по материалам), атомики
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dff
import numpy as np
def chunks(b, p, end):
    while p + 12 <= end:
        t, s, v = struct.unpack_from('<III', b, p)
        e = min(p + 12 + s, end)
        yield t, p + 12, e
        p += 12 + s
def first(b, p, end, typ):
    for t, cp, ce in chunks(b, p, end):
        if t == typ: return cp, ce
    return None
def material_tex(b, p, end):
    # Material(0x7): Struct, Texture(0x6){Struct, String name, String mask}
    for t, cp, ce in chunks(b, p, end):
        if t == 0x6:
            names = [b[sp:se].split(b'\0')[0].decode('latin1') for tt, sp, se in chunks(b, cp, ce) if tt == 0x2]
            return names[0] if names else ''
    return ''
def material_color(b, p, end):
    s = first(b, p, end, 0x1)
    if not s: return (255, 255, 255, 255)
    return tuple(b[s[0] + 4:s[0] + 8])
def geometry(b, p, end):
    """p..end — тело чанка Geometry (размеры расширений в мобильных DFF врут — ищем 0x50E/0x510 поиском). Возвращает (g, конец)."""
    g = {'mats': [], 'colors': [], 'V': None, 'UV': None, 'C': None, 'tris': []}
    st = first(b, p, end, 0x1)
    flags, ntex, native, ntri, nv, nmorph = struct.unpack_from('<HBBIII', b, st[0])
    g['flags'] = flags; g['native'] = native; g['ntri_decl'] = ntri; g['nv_decl'] = nv
    ml = first(b, p, end, 0x8)
    after = st[1]
    if ml:
        after = ml[1]
        for t, cp, ce in chunks(b, ml[0], ml[1]):
            if t == 0x7: g['mats'].append(material_tex(b, cp, ce)); g['colors'].append(material_color(b, cp, ce))
    i = b.find(struct.pack('<I', 0x50E), after); j = b.find(struct.pack('<I', 0x510), after)
    if i < 0 or j < 0: return g, end
    size = struct.unpack_from('<I', b, j + 4)[0]
    q = j + 12; na = struct.unpack_from('<I', b, q)[0]
    if not 1 <= na <= 8: return g, end
    attrs = [struct.unpack_from('<6I', b, q + 4 + k * 24) for k in range(na)]
    stride = attrs[0][4]; vq = q + 4 + na * 24; nvv = nv if nv > 0 else (size - 4 - na * 24) // stride
    size = 4 + na * 24 + nvv * stride
    raw = np.frombuffer(b[vq:vq + nvv * stride], dtype=np.uint8).reshape(nvv, stride)
    V = np.zeros((nvv, 3)); UV = np.zeros((nvv, 2)); C = np.full((nvv, 4), 255.0)
    for idx, typ, norm, cnt, strd, off in attrs:
        w = {0: 4, 1: 1, 2: 1, 3: 2, 4: 2, 5: 1}.get(typ, 4) * cnt
        cols = np.ascontiguousarray(raw[:, off:off + w])
        if idx == 0 and typ == 0: V = cols.view('<f4').reshape(nvv, cnt)[:, :3].astype(float)
        elif idx == 1 and typ == 3: UV = cols.view('<i2').reshape(nvv, cnt).astype(float) / 512.0
        elif idx == 1 and typ == 0: UV = cols.view('<f4').reshape(nvv, cnt).astype(float)
        elif idx == 3 and typ == 2: C = cols.reshape(nvv, cnt).astype(float)
    g['V'], g['UV'], g['C'] = V, UV, C
    fl, nm, tot = struct.unpack_from('<III', b, i + 12); r = i + 24
    for m in range(nm):
        n, mat = struct.unpack_from('<II', b, r); r += 8
        idx = struct.unpack_from('<%dH' % n, b, r); r += 2 * n
        T = []
        if fl == 1:
            for k in range(n - 2):
                a, c, d = idx[k], idx[k + 1], idx[k + 2]
                if a == c or c == d or a == d: continue
                T.append((a, c, d) if k % 2 == 0 else (c, a, d))
        else:
            for k in range(0, n - 2, 3): T.append(idx[k:k + 3])
        T = [t for t in T if max(t) < nvv]
        g['tris'].append((mat, np.array(T, dtype=np.int64).reshape(-1, 3)))
    return g, j + 12 + size
def load(name):
    b = dff.raw(name + '.dff')
    if not b: return None
    out = {'frames': [], 'geoms': [], 'atomics': [], 'clumps': 0, 'ngeom_decl': 0}
    for t, cp, ce in chunks(b, 0, 64):
        pass
    t, s, v = struct.unpack_from('<III', b, 0)
    if t != 0x10: return out
    out['clumps'] = 1
    for t2, p2, e2 in chunks(b, 12, len(b)):
        if t2 == 0x0E:
            for t3, p3, e3 in chunks(b, p2, e2):
                if t3 == 0x3:
                    for t4, p4, e4 in chunks(b, p3, e3):
                        if t4 == 0x253F2FE: out['frames'].append(b[p4:e4].decode('latin1'))
        elif t2 == 0x1A:
            sp = first(b, p2, e2, 0x1)
            ng = struct.unpack_from('<I', b, sp[0])[0]; out['ngeom_decl'] = ng
            p = sp[1]
            for k in range(ng):
                # заголовок Geometry
                while p + 24 <= len(b):
                    tt, ss, vv = struct.unpack_from('<III', b, p)
                    if tt == 0x0F and struct.unpack_from('<I', b, p + 12)[0] == 1: break
                    p += 1
                if p + 24 > len(b): break
                ss = struct.unpack_from('<I', b, p + 4)[0]
                g, endg = geometry(b, p + 12, min(len(b), p + 12 + ss))
                out['geoms'].append(g); p = max(endg, p + 12)
            break
    # атомики — поиском (размеры чанков в мобильных DFF врут)
    p = 0; ver = struct.unpack_from('<I', b, 8)[0]
    while True:
        i = b.find(struct.pack('<I', 0x14), p)
        if i < 0 or i + 40 > len(b): break
        tt, ss, vv = struct.unpack_from('<III', b, i); t2, s2, v2 = struct.unpack_from('<III', b, i + 12)
        if t2 == 1 and s2 == 16 and v2 == vv and vv == ver and ss < 400:
            fr, gi, f1, f2 = struct.unpack_from('<4I', b, i + 24); out['atomics'].append((fr, gi))
        p = i + 1
    return out
if __name__ == '__main__':
    for n in sys.argv[1:]:
        m = load(n)
        if not m: print(n, 'нет DFF'); continue
        print(n, 'clumps', m['clumps'], 'frames', m['frames'], 'atomics', m['atomics'], 'geoms', len(m['geoms']))
        for g in m['geoms']:
            print('  verts', None if g['V'] is None else len(g['V']), 'tris', sum(len(t) for _, t in g['tris']), 'mats', g['mats'])
