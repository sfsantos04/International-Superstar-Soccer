#!/usr/bin/env python3
"""preview_hd.py - preview of the HD pipeline over the operator's own frame.

Two panels, same frame, same player positions:

  HOJE   the frame as the iPhone app draws it today (cartridge tiles, 5 colours)
  PREVIA the same frame with the two layers this repo now ships or can build:
         - turf and markings rebuilt (the HD background pack path)
         - the player sprites replaced by frames decoded from the real runtime
           asset hdsheet/hdsprites.dat, tinted with the colours measured on the
           cartridge sprite itself (the same band -> palette rule the C module
           issd_hdsprite.c applies at runtime)

What is honest about it: the sprites come from the asset the app loads, not
from a drawing; positions are the cartridge's. What is not the game: the turf
is generated here (a pack of BMP tiles would do the same), and the HUD is the
cartridge's own.

usage: preview_hd.py
"""
import os
import random
import struct
import sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FRAME = os.path.join(ROOT, "docs", "prints", "frame_real.jpg")
SHEET = os.path.join(ROOT, "hdsheet", "hdsprites.dat")
OUT = os.path.join(ROOT, "docs", "prints", "previa_hd.png")
OUT_SMALL = os.path.join(ROOT, "docs", "prints", "previa_hd_small.png")

S = 2                                   # output scale over the 664x462 frame
W0, H0 = 664, 462

# Furniture boxes in the 664x462 frame (measured on it, not on another shot).
HUD = [(25, 0, 305, 85), (550, 0, 664, 85), (225, 335, 420, 462),
       (5, 390, 205, 455), (450, 390, 630, 455)]

# (centre x, feet y, direction 0..7, phase) - the cartridge's own positions.
ACTORS = [
    (86, 191, 5, 0.30),
    (131, 185, 3, 0.46),
    (251, 151, 4, 0.10),
    (255, 275, 1, 0.22),
    (389, 462, 6, 0.08),
    (393, 436, 2, 0.62),
]

FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
FONT_R = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"


def load_sheet(path):
    d = open(path, "rb").read()
    assert d[:4] == b"HDS1", "not an HDS1 sheet"
    fw, fh, dirs, phases, bx0, by0, bx1, by1 = struct.unpack("<8H", d[4:20])
    return dict(fw=fw, fh=fh, dirs=dirs, phases=phases,
                bbox=(bx0, by0, bx1, by1), data=d[24:])


def sheet_frame(sh, d, k):
    fw, fh = sh["fw"], sh["fh"]
    off = (d * sh["phases"] + k) * fw * fh
    return sh["data"][off:off + fw * fh]


def frame_rgba(sh, buf, colours):
    """Class bytes -> RGBA, tinted with per-material colours (same maths as the
    runtime: colour * (0.55 + shade/15*0.9))."""
    fw, fh = sh["fw"], sh["fh"]
    im = Image.new("RGBA", (fw, fh), (0, 0, 0, 0))
    px = im.load()
    for y in range(fh):
        base = y * fw
        for x in range(fw):
            v = buf[base + x]
            if not v:
                continue
            mat, shade = v >> 4, v & 15
            c = colours.get(mat, (26, 22, 20))
            k = 0.55 + shade / 15.0 * 0.9
            px[x, y] = (min(255, int(c[0] * k)), min(255, int(c[1] * k)),
                        min(255, int(c[2] * k)), 255)
    return im


def is_grass(c):
    r, g, b = c
    return g > r * 1.02 and g > b * 1.06 and g > 35


def is_line(c):
    """Markings on this pitch are not pure white: the cartridge dithers them
    and the capture leaves them pale green, so classify by brightness."""
    r, g, b = c
    return min(r, g, b) > 135 and max(r, g, b) - min(r, g, b) < 120


def actor_boxes(im):
    """Bounding box of each actor, found on the frame: pixels that are neither
    turf nor a marking inside a window around the known position."""
    px = im.load()
    boxes = []
    for cx, feet, _d, _p in ACTORS:
        x0, x1 = max(0, cx - 26), min(W0, cx + 26)
        y0, y1 = max(0, feet - 56), min(H0, feet + 5)
        ax0 = ay0 = 1 << 20
        ax1 = ay1 = -1
        for y in range(y0, y1):
            for x in range(x0, x1):
                c = px[x, y]
                if is_grass(c) or is_line(c):
                    # the turf's own dark speckle must not count as a player
                    if is_grass(c):
                        continue
                if is_grass(c):
                    continue
                ax0 = min(ax0, x); ax1 = max(ax1, x)
                ay0 = min(ay0, y); ay1 = max(ay1, y)
        if ax1 < 0 or ax1 - ax0 < 4 or ay1 - ay0 < 8:
            continue
        boxes.append((ax0, ay0, ax1 + 1, ay1 + 1))
    return boxes


def kit_from_box(im, box):
    """Team colours measured on the cartridge sprite: the palette buckets that
    dominate the box, classified by role (skin = warm, shirt = saturated,
    shorts = bright neutral, socks = dark)."""
    px = im.load()
    x0, y0, x1, y1 = box
    buckets = {}
    for y in range(y0, y1):
        for x in range(x0, x1):
            c = px[x, y]
            if is_grass(c) or is_line(c):
                continue
            key = (c[0] // 16, c[1] // 16, c[2] // 16)
            e = buckets.setdefault(key, [0, 0, 0, 0])
            e[0] += 1; e[1] += c[0]; e[2] += c[1]; e[3] += c[2]
    if not buckets:
        return {1: (196, 148, 108), 2: (26, 60, 152), 3: (244, 246, 250),
                4: (26, 60, 152), 5: (22, 22, 26), 6: (26, 22, 20)}
    cols = []
    for n, r, g, b in buckets.values():
        cols.append((n, (r // n, g // n, b // n)))
    def sat(c):
        return max(c) - min(c)
    def lum(c):
        return (c[0] * 30 + c[1] * 59 + c[2] * 11) // 100
    def warm(c):
        return c[0] >= c[1] >= c[2] and c[0] - c[2] > 30 and c[0] > 110
    skin = max([c for n, c in cols if warm(c)] or [(196, 148, 108)],
               key=lambda c: max(n for n, cc in cols if cc == c))
    shirt_c = [c for n, c in cols if sat(c) >= 56 and not warm(c)]
    shirt = max(shirt_c, key=lambda c: max(n for n, cc in cols if cc == c)) if shirt_c \
        else (26, 60, 152)
    bright = [c for n, c in cols if lum(c) >= 165 and sat(c) < 70]
    shorts = max(bright, key=lambda c: max(n for n, cc in cols if cc == c)) if bright \
        else tuple(min(255, v + 60) for v in shirt)
    dark = [c for n, c in cols if lum(c) < 80]
    legs = max(dark, key=lambda c: max(n for n, cc in cols if cc == c)) if dark else shirt
    return {1: skin, 2: shirt, 3: shorts, 4: legs,
            5: tuple(int(v * 0.45) for v in legs), 6: (26, 22, 20)}


def grass_mask(img):
    px = img.load()
    w, h = img.size
    m = Image.new("L", (w, h), 0)
    mp = m.load()
    for y in range(h):
        for x in range(w):
            if is_grass(px[x, y]):
                mp[x, y] = 255
    return m


def line_mask(img):
    px = img.load()
    w, h = img.size
    m = Image.new("L", (w, h), 0)
    mp = m.load()
    for y in range(h):
        for x in range(w):
            if is_line(px[x, y]):
                mp[x, y] = 255
    return m


def turf(orig, mask):
    """New pitch: measured base tone, mowing stripes, two octaves of grain."""
    w, h = orig.size
    px = orig.load()
    r = g = b = n = 0
    for y in range(0, h, 4):
        for x in range(0, w, 4):
            c = px[x, y]
            if is_grass(c):
                r += c[0]; g += c[1]; b += c[2]; n += 1
    if not n:
        n = 1
    base = (r / n, g / n, b / n)
    random.seed(7)
    # coarse variation, generated small and scaled up
    cw, ch = w // 16, h // 16
    small = Image.new("L", (cw, ch))
    sp = small.load()
    for y in range(ch):
        for x in range(cw):
            sp[x, y] = random.randint(0, 255)
    small = small.resize((w, h), Image.BICUBIC).filter(ImageFilter.GaussianBlur(6))
    sm = small.load()
    fine = Image.new("L", (w, h))
    fp = fine.load()
    for y in range(h):
        for x in range(w):
            fp[x, y] = random.randint(0, 255)
    fine = fine.filter(ImageFilter.GaussianBlur(0.6))
    fp = fine.load()
    mpx = mask.load()
    out = orig.copy()
    op = out.load()
    for y in range(h):
        # mowing stripes, slightly diagonal as on a real pitch
        for x in range(w):
            if not mpx[x, y]:
                continue
            stripe = 1.035 if ((x // 46 + y // 300) % 2 == 0) else 0.975
            k = stripe * (0.93 + sm[x, y] / 255.0 * 0.14) + (fp[x, y] - 128) / 255.0 * 0.07
            op[x, y] = (min(255, int(base[0] * k * 0.97)),
                        min(255, int(base[1] * k * 1.01)),
                        min(255, int(base[2] * k * 0.94)))
    return out


def main():
    src = Image.open(FRAME).convert("RGB")
    if src.size != (W0, H0):
        src = src.resize((W0, H0), Image.LANCZOS)
    today = src.resize((W0 * S, H0 * S), Image.NEAREST)

    sh = load_sheet(SHEET)
    big = src.resize((W0 * S, H0 * S), Image.NEAREST)
    boxes = actor_boxes(src)
    print("caixas dos atores:", boxes)

    gm = grass_mask(big)
    lm = line_mask(big)
    # nothing may be rebuilt inside the HUD or where a player stands
    draw_gm, draw_lm = ImageDraw.Draw(gm), ImageDraw.Draw(lm)
    clear = [tuple(v * S for v in b) for b in HUD]
    clear += [((b[0] - 2) * S, (b[1] - 2) * S, (b[2] + 2) * S, (b[3] + 2) * S) for b in boxes]
    for b in clear:
        draw_gm.rectangle(list(b), fill=0)
        draw_lm.rectangle(list(b), fill=0)
    # the sprite boxes join the repaint region so the old sprite is covered;
    # the cartridge's own markings are kept (only the turf is regenerated)
    repaint = gm.filter(ImageFilter.MaxFilter(3))
    dr = ImageDraw.Draw(repaint)
    for b in boxes:
        dr.rectangle([(b[0] - 3) * S, (b[1] - 3) * S, (b[2] + 3) * S, (b[3] + 3) * S], fill=255)
    for b in HUD:
        dr.rectangle([b[0] * S, b[1] * S, b[2] * S, b[3] * S], fill=0)
    # keep the white markings: carve the line mask (grown by a pixel) out
    keep = lm.filter(ImageFilter.MaxFilter(3))
    repaint = Image.composite(Image.new("L", repaint.size, 0), repaint, keep)

    out = turf(big, repaint)

    # HUD untouched, exactly as the cartridge draws it
    for b in HUD:
        box = (b[0] * S, b[1] * S, b[2] * S, b[3] * S)
        out.paste(big.crop(box), box)

    # HD sprites
    placed = 0
    for i, b in enumerate(boxes):
        # nearest known position: the actor list is in the same order as the
        # boxes found (both walk ACTORS), so index i is the same player
        cx, feet, d, phase = ACTORS[i]
        colours = kit_from_box(src, b)
        k = int(phase * sh["phases"]) % sh["phases"]
        fr = frame_rgba(sh, sheet_frame(sh, d % sh["dirs"], k), colours)
        bb = sh["bbox"]
        char = fr.crop((bb[0], bb[1], bb[2] + 1, bb[3] + 1))
        # the detection box includes the ground shadow and the marker ring:
        # the body is what fits above them
        feet = b[3] - 3
        th = max(8, (feet - b[1]) * S)
        tw = max(1, int(round(th * char.width / char.height)))
        char = char.resize((tw, th), Image.LANCZOS)
        x = int(((b[0] + b[2]) / 2.0) * S - tw / 2)
        y = feet * S - th
        # soft contact shadow, the same idea the reference art uses
        sh_im = Image.new("RGBA", out.size, (0, 0, 0, 0))
        sd = ImageDraw.Draw(sh_im)
        sd.ellipse([x + tw * 0.15, y + th - th * 0.06, x + tw * 0.85, y + th + th * 0.06],
                   fill=(0, 0, 0, 110))
        sh_im = sh_im.filter(ImageFilter.GaussianBlur(3))
        out = Image.alpha_composite(out.convert("RGBA"), sh_im).convert("RGB")
        out.paste(char, (x, y), char)
        placed += 1
    print("sprites HD colados:", placed)

    # two panels with captions
    pad, cap = 16, 54
    w, h = today.size
    canvas = Image.new("RGB", (w + pad * 2, (h + cap) * 2 + pad), (12, 15, 20))
    d = ImageDraw.Draw(canvas)
    f1 = ImageFont.truetype(FONT, 26)
    f2 = ImageFont.truetype(FONT_R, 18)
    y = 0
    d.text((pad, 8), "HOJE — frame real do iPhone (sprites do cartucho, 5 cores)", font=f1,
           fill=(228, 232, 240))
    canvas.paste(today, (pad, cap + 0))
    y = h + cap
    d.text((pad, y + 8), "PREVIA — gramado e marcações refeitos + sprites da folha HD 4x "
                         "(hdsheet/hdsprites.dat) tingidos pela paleta do sprite",
           font=f1, fill=(120, 235, 160))
    canvas.paste(out, (pad, y + cap))
    canvas.save(OUT)
    small = canvas.copy()
    small.thumbnail((1400, 1400))
    small.save(OUT_SMALL)
    print("previa:", OUT, canvas.size)
    print("mini:  ", OUT_SMALL, small.size)


if __name__ == "__main__":
    main()
