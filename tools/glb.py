#!/usr/bin/env python3
"""glb.py - minimal glTF-binary loader + CPU skinning + software rasteriser.

Enough of glTF 2.0 to run a rigged character without a GPU:
  * accessors (POSITION / NORMAL / JOINTS_0 / WEIGHTS_0 / indices)
  * node hierarchy + skin (joints, inverse bind matrices)
  * animation sampling (translation / rotation / scale, linear + slerp)
  * per-vertex skinning and a z-buffered triangle rasteriser with smooth
    normals, a key light, ambient, rim and a per-vertex colour (the kit).
"""
import json
import math
import struct


# ------------------------------------------------------------------ mat4 ----
def m_identity():
    return [1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0]


def m_mul(a, b):
    o = [0.0] * 16
    for r in range(4):
        for c in range(4):
            o[r * 4 + c] = (a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] +
                            a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c])
    return o


def m_trs(t, q, s):
    x, y, z, w = q
    xx, yy, zz = x * x, y * y, z * z
    xy, xz, yz = x * y, x * z, y * z
    wx, wy, wz = w * x, w * y, w * z
    # column-vector convention: rotation in the upper-left 3x3, translation in
    # the fourth COLUMN (indices 3, 7, 11) - the same layout m_apply assumes.
    return [(1 - 2 * (yy + zz)) * s[0], 2 * (xy - wz) * s[0], 2 * (xz + wy) * s[0], t[0],
            2 * (xy + wz) * s[1], (1 - 2 * (xx + zz)) * s[1], 2 * (yz - wx) * s[1], t[1],
            2 * (xz - wy) * s[2], 2 * (yz + wx) * s[2], (1 - 2 * (xx + yy)) * s[2], t[2],
            0, 0, 0, 1.0]


def m_invert(m):
    """Inverse of an affine 4x4 (row-major, translation in the 4th column)."""
    a, b, c = m[0], m[1], m[2]
    d, e, f = m[4], m[5], m[6]
    g, h, i = m[8], m[9], m[10]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        return m_identity()
    id_ = 1.0 / det
    ia = (e * i - f * h) * id_
    ib = (c * h - b * i) * id_
    ic = (b * f - c * e) * id_
    idd = (f * g - d * i) * id_
    ie = (a * i - c * g) * id_
    iff = (c * d - a * f) * id_
    ig = (d * h - e * g) * id_
    ih = (b * g - a * h) * id_
    ii = (a * e - b * d) * id_
    tx, ty, tz = m[3], m[7], m[11]
    return [ia, ib, ic, -(ia * tx + ib * ty + ic * tz),
            idd, ie, iff, -(idd * tx + ie * ty + iff * tz),
            ig, ih, ii, -(ig * tx + ih * ty + ii * tz),
            0, 0, 0, 1.0]


def m_apply(m, p):
    x, y, z = p
    return (m[0] * x + m[1] * y + m[2] * z + m[3],
            m[4] * x + m[5] * y + m[6] * z + m[7],
            m[8] * x + m[9] * y + m[10] * z + m[11])


def m_apply_dir(m, p):
    x, y, z = p
    return (m[0] * x + m[1] * y + m[2] * z,
            m[4] * x + m[5] * y + m[6] * z,
            m[8] * x + m[9] * y + m[10] * z)


# --------------------------------------------------------------- loading ----
class GLB:
    def __init__(self, path):
        d = open(path, "rb").read()
        magic, ver, total = struct.unpack("<III", d[:12])
        if magic != 0x46546C67:
            raise ValueError("not a glb")
        self.bin = b""
        js = None
        off = 12
        while off < len(d):
            clen, ctype = struct.unpack("<II", d[off:off + 8])
            chunk = d[off + 8:off + 8 + clen]
            if ctype == 0x4E4F534A:
                js = json.loads(chunk)
            elif ctype == 0x004E4942:
                self.bin = chunk
            off += 8 + clen
        self.j = js
        self._acc = {}

    def image(self, idx):
        from PIL import Image
        import io
        im = self.j["images"][idx]
        bv = self.j["bufferViews"][im["bufferView"]]
        off = bv.get("byteOffset", 0)
        return Image.open(io.BytesIO(self.bin[off:off + bv["byteLength"]])).convert("RGB")

    def accessor(self, idx):
        if idx in self._acc:
            return self._acc[idx]
        a = self.j["accessors"][idx]
        n = a["count"]
        comp = {5126: ("f", 4), 5125: ("I", 4), 5123: ("H", 2), 5121: ("B", 1),
                5122: ("h", 2)}[a["componentType"]]
        per = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
        bv = self.j["bufferViews"][a["bufferView"]]
        base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
        stride = bv.get("byteStride", 0) or (per * comp[1])
        out = []
        for i in range(n):
            o = base + i * stride
            vals = struct.unpack_from("<" + comp[0] * per, self.bin, o)
            out.append(vals[0] if per == 1 else vals)
        self._acc[idx] = out
        return out


# ------------------------------------------------------------ skinning -----
def quat_slerp(a, b, t):
    d = sum(x * y for x, y in zip(a, b))
    if d < 0:
        b = tuple(-x for x in b)
        d = -d
    if d > 0.9995:
        o = tuple(a[i] + (b[i] - a[i]) * t for i in range(4))
    else:
        th = math.acos(max(-1.0, min(1.0, d)))
        s = math.sin(th)
        w1, w2 = math.sin((1 - t) * th) / s, math.sin(t * th) / s
        o = tuple(a[i] * w1 + b[i] * w2 for i in range(4))
    l = math.sqrt(sum(x * x for x in o)) or 1.0
    return tuple(x / l for x in o)


class Model:
    def __init__(self, path, skip_joints=True):
        g = GLB(path)
        self.g = g
        j = g.j
        # merge every primitive of every mesh: Xbot ships the joint spheres
        # in one mesh and the actual body in another.
        self.pos, self.nrm, self.joints, self.weights, self.idx = [], [], [], [], []
        self.uv, self.texidx, self.textures = [], [], {}
        for mesh in j["meshes"]:
            matname = ""
            if mesh["primitives"]:
                mi = mesh["primitives"][0].get("material")
                if mi is not None:
                    matname = (j["materials"][mi].get("name") or "").lower()
            if skip_joints and ("joint" in matname or "joints" in matname):
                continue          # Xbot ships the rig spheres as a separate mesh
            for prim in mesh["primitives"]:
                off = len(self.pos)
                self.pos.extend(g.accessor(prim["attributes"]["POSITION"]))
                uv = prim["attributes"].get("TEXCOORD_0")
                self.uv.extend(g.accessor(uv) if uv else [(0.0, 0.0)] *
                               len(g.accessor(prim["attributes"]["POSITION"])))
                self.texidx.extend([prim.get("material", -1)] *
                                   len(g.accessor(prim["attributes"]["POSITION"])))
                self.nrm.extend(g.accessor(prim["attributes"]["NORMAL"]))
                self.joints.extend(g.accessor(prim["attributes"]["JOINTS_0"]))
                self.weights.extend(g.accessor(prim["attributes"]["WEIGHTS_0"]))
                if "indices" in prim:
                    self.idx.extend(i + off for i in g.accessor(prim["indices"]))
                else:
                    self.idx.extend(range(off, off + len(self.pos) - off))
        skin = j["skins"][0]
        self.joint_nodes = skin["joints"]
        # Bind matrices are recomputed from the rest pose instead of trusting
        # the file's MAT4 layout: skin = global_anim * inverse(global_rest)
        # then holds by construction.
        self.nodes = j["nodes"]
        self.parent = {}
        for i, n in enumerate(self.nodes):
            for c in n.get("children", []):
                self.parent[c] = i
        self.ibm = [m_identity() for _ in self.joint_nodes]
        for ji, node in enumerate(self.joint_nodes):
            self.anim = None
            self.t = 0.0
            self.ibm[ji] = m_invert(self.global_matrix(node))
        for mi, mat in enumerate(j.get("materials", [])):
            tex = mat.get("pbrMetallicRoughness", {}).get("baseColorTexture")
            if tex:
                self.textures[mi] = g.image(j["textures"][tex["index"]]["source"])
        self.anims = {}
        for a in j.get("animations", []):
            chans = []
            for ch in a["channels"]:
                smp = a["samplers"][ch["sampler"]]
                chans.append((ch["target"]["node"], ch["target"]["path"],
                              g.accessor(smp["input"]), g.accessor(smp["output"])))
            self.anims[a.get("name", "?")] = chans

    def rest(self, node):
        n = self.nodes[node]
        return (n.get("translation", (0, 0, 0)), n.get("rotation", (0, 0, 0, 1)),
                n.get("scale", (1, 1, 1)))

    def local(self, node, anim, t):
        tr, ro, sc = self.rest(node)
        if anim:
            for (nd, path, times, vals) in anim:
                if nd != node:
                    continue
                if t <= times[0]:
                    v = vals[0]
                elif t >= times[-1]:
                    v = vals[-1]
                else:
                    k = 0
                    while k + 1 < len(times) and times[k + 1] < t:
                        k += 1
                    span = times[k + 1] - times[k] or 1e-6
                    f = (t - times[k]) / span
                    if path == "rotation":
                        v = quat_slerp(vals[k], vals[k + 1], f)
                    else:
                        v = tuple(vals[k][i] + (vals[k + 1][i] - vals[k][i]) * f
                                  for i in range(len(vals[k])))
                if path == "translation":
                    tr = v
                elif path == "rotation":
                    ro = v
                elif path == "scale":
                    sc = v
        return m_trs(tr, ro, sc)

    def global_matrix(self, node):
        m = m_identity()
        chain = []
        n = node
        while n is not None:
            chain.append(n)
            n = self.parent.get(n)
        for n in reversed(chain):
            m = m_mul(m, self.local(n, self.anim, self.t))
        return m

    def skin_mats(self, anim_name, t):
        self.anim = self.anims.get(anim_name)
        self.t = t
        mats = []
        for ji, node in enumerate(self.joint_nodes):
            g = self.global_matrix(node)
            mats.append(m_mul(g, self.ibm[ji]))
        return mats

    def deformed(self, anim_name, t):
        mats = self.skin_mats(anim_name, t)
        out_p, out_n = [], []
        for i, p in enumerate(self.pos):
            js, ws = self.joints[i], self.weights[i]
            acc = [0.0, 0.0, 0.0]
            accn = [0.0, 0.0, 0.0]
            for k in range(4):
                w = ws[k]
                if w <= 0:
                    continue
                m = mats[js[k]]
                q = m_apply(m, p)
                acc[0] += q[0] * w
                acc[1] += q[1] * w
                acc[2] += q[2] * w
                nn = m_apply_dir(m, self.nrm[i])
                accn[0] += nn[0] * w
                accn[1] += nn[1] * w
                accn[2] += nn[2] * w
            out_p.append(tuple(acc))
            l = math.sqrt(sum(c * c for c in accn)) or 1.0
            out_n.append((accn[0] / l, accn[1] / l, accn[2] / l))
        return out_p, out_n

    def tris(self):
        idx = self.idx
        return [(idx[i], idx[i + 1], idx[i + 2]) for i in range(0, len(idx) - 2, 3)]


# ---------------------------------------------------------- rasteriser -----
def render(pos, nrm, tris, colours, W, H, scale, ox, oy, light=(0.42, 0.74, 0.52),
           ambient=0.30, rim=0.26, uvs=None, textures=None, texidx=None,
           tint=(255, 255, 255), mats=None, mat_out=None):
    img = [[None] * W for _ in range(H)]
    zb = [[-1e18] * W for _ in range(H)]
    if mat_out is not None:
        for _r in mat_out:
            for _i in range(len(_r)):
                _r[_i] = 0
    lx, ly, lz = light
    l = math.sqrt(lx * lx + ly * ly + lz * lz)
    lx, ly, lz = lx / l, ly / l, lz / l
    for (a, b, c) in tris:
        p0, p1, p2 = pos[a], pos[b], pos[c]
        if p0 is None:
            continue
        x0, y0, z0 = ox + p0[0] * scale, oy - p0[1] * scale, p0[2]
        x1, y1, z1 = ox + p1[0] * scale, oy - p1[1] * scale, p1[2]
        x2, y2, z2 = ox + p2[0] * scale, oy - p2[1] * scale, p2[2]
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if area >= -1e-7:
            continue
        inv = 1.0 / area
        minx = max(0, int(min(x0, x1, x2)))
        maxx = min(W - 1, int(max(x0, x1, x2)) + 1)
        miny = max(0, int(min(y0, y1, y2)))
        maxy = min(H - 1, int(max(y0, y1, y2)) + 1)
        if minx > maxx or miny > maxy:
            continue
        col = colours[a]
        n0, n1, n2 = nrm[a], nrm[b], nrm[c]
        tex = None
        if textures and uvs is not None and texidx is not None:
            tex = textures.get(texidx[a])
        tu0 = tu1 = tu2 = tv0 = tv1 = tv2 = 0.0
        if tex is not None:
            tu0, tv0 = uvs[a]
            tu1, tv1 = uvs[b]
            tu2, tv2 = uvs[c]
            TW, TH = tex.size
            tp = tex.load()
        for py in range(miny, maxy + 1):
            cy = py + 0.5
            row, zrow = img[py], zb[py]
            for px in range(minx, maxx + 1):
                cx = px + 0.5
                w0 = ((x1 - cx) * (y2 - cy) - (x2 - cx) * (y1 - cy)) * inv
                if w0 < 0:
                    continue
                w1 = ((x2 - cx) * (y0 - cy) - (x0 - cx) * (y2 - cy)) * inv
                if w1 < 0:
                    continue
                w2 = 1.0 - w0 - w1
                if w2 < 0:
                    continue
                z = w0 * z0 + w1 * z1 + w2 * z2
                if z <= zrow[px]:
                    continue
                zrow[px] = z
                nx = w0 * n0[0] + w1 * n1[0] + w2 * n2[0]
                ny = w0 * n0[1] + w1 * n1[1] + w2 * n2[1]
                nz = w0 * n0[2] + w1 * n1[2] + w2 * n2[2]
                nl = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
                nx, ny, nz = nx / nl, ny / nl, nz / nl
                lam = max(0.0, nx * lx + ny * ly + nz * lz)
                k = ambient + 0.85 * lam + rim * (1.0 - max(0.0, nz)) ** 2
                if tex is not None:
                    u = w0 * tu0 + w1 * tu1 + w2 * tu2
                    v = w0 * tv0 + w1 * tv1 + w2 * tv2
                    tx = int(u * TW) % TW
                    ty = int(v * TH) % TH
                    c0 = tp[tx, ty]
                    r = c0[0] * tint[0] / 255.0
                    g2 = c0[1] * tint[1] / 255.0
                    b2 = c0[2] * tint[2] / 255.0
                else:
                    r, g2, b2 = col[0], col[1], col[2]
                row[px] = (min(255, int(r * k)), min(255, int(g2 * k)),
                           min(255, int(b2 * k)))
                if mat_out is not None and mats is not None:
                    mat_out[py][px] = mats[a]
    return img
