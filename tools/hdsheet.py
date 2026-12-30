#!/usr/bin/env python3
"""hdsheet.py - bake the HD player sprite sheet the port draws on top of the frame.

The runtime (ISSDNative/issd_hdsprite.c) does not render 3D. It blits a sheet
that was rendered once, offline, from a rigged character: 8 facing directions x
6 phases of the run cycle at 4x the cartridge sprite box (224x264), with a
per-pixel material class and a shading level instead of final colours, so the
same sheet can be tinted with each team's real palette on the device.

Asset layout (little endian), file hdsheet/hdsprites.dat:

    0  "HDS1"            4 bytes
    4  u16 frame_w       224
    6  u16 frame_h       264
    8  u16 dirs           8
   10  u16 phases         6
   12  u16 bbox_x0       character bounding box inside a frame, over all frames
   14  u16 bbox_y0
   16  u16 bbox_x1
   18  u16 bbox_y1
   20  u32 reserved      0
   24  payload: dirs*phases*frame_w*frame_h bytes, ordered [dir][phase],
       row-major. Each byte is 0 for transparent, otherwise
       (material << 4) | shade, material 1..6, shade 0..15 (0 = darkest).

Materials: 1 skin, 2 shirt, 3 shorts, 4 socks, 5 boots, 6 dark (eyes/hair).

usage: hdsheet.py [--proof]   (run from anywhere; paths are relative to the repo)
"""
import os
import sys
import math
import struct

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import glb

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODEL = os.path.join(ROOT, "art", "Xbot.glb")
OUT_DIR = os.path.join(ROOT, "hdsheet")
ASSET = os.path.join(OUT_DIR, "hdsprites.dat")
PRINT = os.path.join(ROOT, "docs", "prints", "hdsprites_folha.png")

SCALE = 4                     # 4x the cartridge sprite box
FRAME_W = 56 * SCALE          # 224
FRAME_H = 66 * SCALE          # 264
DIRS = 8
PHASES = 6

MAT_SKIN, MAT_SHIRT, MAT_SHORTS, MAT_SOCKS, MAT_BOOTS, MAT_DARK = 1, 2, 3, 4, 5, 6

# The same palette the offline previews used (kit 0). Only used to render the
# shading that is then normalised into `shade`; the runtime replaces the hue
# with the team colours taken from CGRAM.
KIT = dict(shirt=(26, 60, 152), shorts=(244, 246, 250), socks=(26, 60, 152),
           boots=(22, 22, 26), skin=(196, 148, 108))


def vertex_materials(m):
    """Material id per vertex, from the joint the vertex is bound to."""
    out = []
    for i in range(len(m.pos)):
        j = m.joints[i]
        w = m.weights[i]
        dom = j[max(range(4), key=lambda k: w[k])]
        nm = m.nodes[m.joint_nodes[dom]].get("name", "").split(":")[-1]
        if nm in ("LeftEye", "RightEye"):
            mat = MAT_DARK
        elif "Foot" in nm or "Toe" in nm:
            mat = MAT_BOOTS
        elif nm.endswith("Leg"):
            mat = MAT_SOCKS
        elif "UpLeg" in nm or nm == "Hips":
            mat = MAT_SHORTS
        elif "ForeArm" in nm or "Hand" in nm:
            mat = MAT_SKIN
        elif nm in ("Neck", "Head", "HeadTop_End"):
            mat = MAT_SKIN
        else:
            mat = MAT_SHIRT
        out.append(mat)
    return out


def material_colour(mat, kit):
    return {
        MAT_SKIN: kit["skin"], MAT_SHIRT: kit["shirt"], MAT_SHORTS: kit["shorts"],
        MAT_SOCKS: kit["socks"], MAT_BOOTS: kit["boots"], MAT_DARK: (26, 22, 20),
    }[mat]


def render_frame(m, tris, mats, phase, yaw):
    """One 224x264 frame: returns (class bytes, bbox of opaque pixels)."""
    pos, nrm = m.deformed("run", phase)
    ymin = min(p[1] for p in pos)
    ymax = max(p[1] for p in pos)
    h = (ymax - ymin) or 1.0
    s = (FRAME_H - 10) / h
    ca, sa = math.cos(yaw), math.sin(yaw)
    pos = [(p[0] * ca + p[2] * sa, p[1], -p[0] * sa + p[2] * ca) for p in pos]
    nrm = [(n[0] * ca + n[2] * sa, n[1], -n[0] * sa + n[2] * ca) for n in nrm]
    cols = [material_colour(mm, KIT) for mm in mats]
    mat_out = [[0] * FRAME_W for _ in range(FRAME_H)]
    rows = glb.render(pos, nrm, tris, cols, FRAME_W, FRAME_H, s,
                      FRAME_W / 2.0, (FRAME_H - 2) + ymin * s,
                      light=(0.42, 0.76, 0.50), ambient=0.30, rim=0.24,
                      mats=mats, mat_out=mat_out)
    buf = bytearray(FRAME_W * FRAME_H)
    x0, y0, x1, y1 = FRAME_W, FRAME_H, -1, -1
    for y in range(FRAME_H):
        row = rows[y]
        base = y * FRAME_W
        for x in range(FRAME_W):
            c = row[x]
            if c is None:
                continue
            mat = mat_out[y][x] or MAT_SHIRT
            # Luminance relative to the material's own base colour: the shade is
            # what the renderer would multiply the base colour by, quantised to
            # 16 levels. At runtime it multiplies the team colour instead.
            base_c = material_colour(mat, KIT)
            lum = c[0] * 30 + c[1] * 59 + c[2] * 11
            blum = base_c[0] * 30 + base_c[1] * 59 + base_c[2] * 11
            k = (lum / blum) if blum else 1.0
            shade = int(round(max(0.0, min(1.999, k)) / 2.0 * 15))
            if shade > 15:
                shade = 15
            buf[base + x] = (mat << 4) | shade
            if x < x0: x0 = x
            if x > x1: x1 = x
            if y < y0: y0 = y
            if y > y1: y1 = y
    return buf, (x0, y0, x1, y1)


def write_asset(frames, bbox):
    os.makedirs(OUT_DIR, exist_ok=True)
    with open(ASSET, "wb") as f:
        f.write(b"HDS1")
        f.write(struct.pack("<8H", FRAME_W, FRAME_H, DIRS, PHASES,
                            bbox[0], bbox[1], bbox[2], bbox[3]))
        f.write(struct.pack("<I", 0))
        for d in range(DIRS):
            for k in range(PHASES):
                f.write(frames[d][k])
    print("asset: %s  %d bytes  (%dx%d, %d dirs x %d phases, bbox %s)"
          % (ASSET, os.path.getsize(ASSET), FRAME_W, FRAME_H, DIRS, PHASES,
             bbox))
    return os.path.getsize(ASSET)


def proof(frames, bbox):
    """Contact sheet + the same frame in three team kits. No game pixels are
    invented: the colours outside the sprite are flat, so this is a preview of
    the asset, not a screenshot of the game."""
    try:
        from PIL import Image
    except Exception as e:
        print("proof skipped (PIL: %s)" % e)
        return
    kits = {
        "azul": dict(shirt=(26, 60, 152), shorts=(244, 246, 250),
                     socks=(26, 60, 152), boots=(22, 22, 26), skin=(196, 148, 108)),
        "vermelho": dict(shirt=(186, 26, 34), shorts=(26, 26, 30),
                         socks=(26, 26, 30), boots=(22, 22, 26), skin=(150, 104, 74)),
        "branco": dict(shirt=(238, 240, 244), shorts=(30, 40, 96),
                       socks=(238, 240, 244), boots=(26, 26, 30), skin=(188, 142, 104)),
    }
    look = {MAT_SKIN: "skin", MAT_SHIRT: "shirt", MAT_SHORTS: "shorts",
            MAT_SOCKS: "socks", MAT_BOOTS: "boots", MAT_DARK: None}

    def paint(buf, kit):
        im = Image.new("RGBA", (FRAME_W, FRAME_H), (0, 0, 0, 0))
        px = im.load()
        for y in range(FRAME_H):
            base = y * FRAME_W
            for x in range(FRAME_W):
                b = buf[base + x]
                if not b:
                    continue
                mat, shade = b >> 4, b & 15
                key = look.get(mat)
                base_c = kit.get(key, (26, 22, 20)) if key else (26, 22, 20)
                k = 0.55 + shade / 15.0 * 0.9
                px[x, y] = (min(255, int(base_c[0] * k)), min(255, int(base_c[1] * k)),
                            min(255, int(base_c[2] * k)), 255)
        return im

    sheet = Image.new("RGB", (DIRS * FRAME_W, PHASES * FRAME_H * 3), (18, 22, 26))
    for row, (name, kit) in enumerate(kits.items()):
        for d in range(DIRS):
            for k in range(PHASES):
                fr = paint(frames[d][k], kit)
                sheet.paste(fr, (d * FRAME_W, (row * PHASES + k) * FRAME_H), fr)
    os.makedirs(os.path.dirname(PRINT), exist_ok=True)
    sheet.save(PRINT)
    # downscaled copy for chat/preview
    small = sheet.copy()
    small.thumbnail((1600, 1600))
    small.save(PRINT.replace(".png", "_small.png"))
    print("proof: %s  %dx%d" % (PRINT, sheet.width, sheet.height))


def main():
    m = glb.Model(MODEL)
    tris = m.tris()
    mats = vertex_materials(m)
    print("modelo: %d verts, %d tris, materiais %s"
          % (len(m.pos), len(tris), sorted(set(mats))))
    frames = [[None] * PHASES for _ in range(DIRS)]
    bbox = [FRAME_W, FRAME_H, -1, -1]
    for d in range(DIRS):
        yaw = d * 2 * math.pi / DIRS
        for k in range(PHASES):
            phase = 0.15 + 0.62 * k / PHASES
            buf, bb = render_frame(m, tris, mats, phase, yaw)
            frames[d][k] = buf
            bbox[0] = min(bbox[0], bb[0]); bbox[1] = min(bbox[1], bb[1])
            bbox[2] = max(bbox[2], bb[2]); bbox[3] = max(bbox[3], bb[3])
        print("  direcao %d/%d (%.0f deg)" % (d + 1, DIRS, math.degrees(yaw)))
    write_asset(frames, tuple(bbox))
    if "--proof" in sys.argv:
        proof(frames, tuple(bbox))


if __name__ == "__main__":
    main()
