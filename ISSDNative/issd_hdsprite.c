/* HD player sprites: blit a pre-rendered 4x sheet over each actor the game drew.
 *
 * Two things make this safe to ship on top of a running cartridge:
 *   - the PPU still draws the original sprite; the HD frame is written into the
 *     already-scaled output buffer afterwards, so a missing sheet, a bad OAM
 *     entry or an actor outside the screen changes nothing in the game;
 *   - the position and size come from the OAM entries that point at the actor's
 *     own character block (the exact address formula ppu_evaluateSprites uses),
 *     and the colours come from that sprite's CGRAM window. No table is guessed.
 */
#include "issd_hdsprite.h"
#include "snes/ppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HDS_MAX_ACTORS 24
#define HDS_MAX_MATCH  64
#define HDS_BLOCK_WORDS 0x180u

typedef struct {
    unsigned block;    /* VRAM word address of the actor's character block */
    unsigned dir;      /* 0..7 */
    float    phase;    /* 0..1 */
} HdsActor;

typedef struct {
    int      x, y, size;
    unsigned oam1;
} HdsMatch;

static struct {
    bool          loaded;
    int           fw, fh, dirs, phases;
    int           bx0, by0, bx1, by1;
    unsigned char *data;
    size_t        size;
} g_sheet;

static HdsActor g_actors[HDS_MAX_ACTORS];
static unsigned g_actor_count;
static unsigned long g_frame;
static int      g_last_drawn;
static int      g_last_bbox[4];
static uint32_t g_last_colour[6];

bool issd_hdsprite_active(void) { return g_sheet.loaded; }
int  issd_hdsprite_frame_width(void) { return g_sheet.loaded ? g_sheet.fw : 0; }
int  issd_hdsprite_frame_height(void) { return g_sheet.loaded ? g_sheet.fh : 0; }
int  issd_hdsprite_directions(void) { return g_sheet.loaded ? g_sheet.dirs : 0; }
int  issd_hdsprite_phases(void) { return g_sheet.loaded ? g_sheet.phases : 0; }
int  issd_hdsprite_last_drawn(void) { return g_last_drawn; }
void issd_hdsprite_last_bbox(int out[4]) { memcpy(out, g_last_bbox, sizeof g_last_bbox); }
void issd_hdsprite_last_colours(uint32_t out[6]) { memcpy(out, g_last_colour, sizeof g_last_colour); }

void issd_hdsprite_close(void)
{
    free(g_sheet.data);
    memset(&g_sheet, 0, sizeof g_sheet);
    g_actor_count = 0;
    g_last_drawn = 0;
}

static unsigned rd16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }

bool issd_hdsprite_load(const char *path)
{
    issd_hdsprite_close();
    if (!path || !*path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    unsigned char head[24];
    if (fread(head, 1, sizeof head, f) != sizeof head || memcmp(head, "HDS1", 4)) {
        fclose(f);
        return false;
    }
    const int fw = (int)rd16(head + 4), fh = (int)rd16(head + 6);
    const int dirs = (int)rd16(head + 8), phases = (int)rd16(head + 10);
    const int bx0 = (int)rd16(head + 12), by0 = (int)rd16(head + 14);
    const int bx1 = (int)rd16(head + 16), by1 = (int)rd16(head + 18);
    if (fw < 8 || fw > 512 || fh < 8 || fh > 512 || dirs < 1 || dirs > 16 ||
        phases < 1 || phases > 16 || bx0 < 0 || by0 < 0 || bx1 < bx0 || by1 < by0 ||
        bx1 >= fw || by1 >= fh) {
        fclose(f);
        return false;
    }
    const size_t want = (size_t)fw * (size_t)fh * (size_t)dirs * (size_t)phases;
    unsigned char *data = (unsigned char *)malloc(want);
    if (!data || fread(data, 1, want, f) != want) {
        free(data);
        fclose(f);
        return false;
    }
    fclose(f);
    g_sheet.data = data; g_sheet.size = want;
    g_sheet.fw = fw; g_sheet.fh = fh; g_sheet.dirs = dirs; g_sheet.phases = phases;
    g_sheet.bx0 = bx0; g_sheet.by0 = by0; g_sheet.bx1 = bx1; g_sheet.by1 = by1;
    g_sheet.loaded = true;
    fprintf(stderr, "[HDSprite] folha %dx%d, %d direcoes x %d fases, caixa %d,%d-%d,%d\n",
            fw, fh, dirs, phases, bx0, by0, bx1, by1);
    return true;
}

void issd_hdsprite_begin_frame(void)
{
    g_actor_count = 0;
}

void issd_hdsprite_note_actor(unsigned block, unsigned dir, float phase)
{
    if (g_actor_count >= HDS_MAX_ACTORS) return;
    if (phase < 0.0f) phase = 0.0f;
    if (phase >= 1.0f) phase -= (float)(int)phase;
    HdsActor *a = &g_actors[g_actor_count++];
    a->block = block & 0x7fffu;
    a->dir = dir & 7u;
    a->phase = phase;
}

/* ---------------------------------------------------------------- helpers -- */

static int ifloor(double v) { const int i = (int)v; return v < (double)i ? i - 1 : i; }
static int iceil(double v)  { const int i = (int)v; return v > (double)i ? i + 1 : i; }

static unsigned cgram_rgb(uint16_t c, uint32_t *out)
{
    unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    *out = (uint32_t)((r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2));
    return 0;
}

static int oam_x(const Ppu *p, int index)
{
    int x = p->oam[index] & 0xff;
    x |= ((p->highOam[index >> 3] >> (index & 7)) & 1) << 8;
    if (x >= 256 + p->extraRightCur) x -= 512;
    return x;
}

static int sprite_size(const Ppu *p, int index)
{
    static const int sizes[8][2] = {
        {8, 16}, {8, 32}, {8, 64}, {16, 32},
        {16, 64}, {32, 64}, {16, 32}, {16, 32}
    };
    const int osz = (p->obsel >> 5) & 7;
    const int big = (p->highOam[index >> 3] >> ((index & 7) + 1)) & 1;
    return sizes[osz][big];
}

/* First pass: which OAM entries point at this actor's character block. */
static int collect(const Ppu *p, const HdsActor *ac, HdsMatch *m, int cap,
                   int bb[4], unsigned *win)
{
    int n = 0;
    int x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
    bool have_win = false;
    *win = 0;
    for (int i = 0; i < 256; i += 2) {
        const unsigned oam1 = p->oam[i + 1];
        const unsigned adr = (oam1 & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
        const unsigned wa = (adr + (oam1 & 0xff) * 16u) & 0x7fffu;
        if (wa < ac->block || wa >= ac->block + HDS_BLOCK_WORDS) continue;
        const int sy = (p->oam[i] >> 8) & 0xff;
        if (sy >= 224) continue;                       /* off screen */
        const int sx = oam_x(p, i), size = sprite_size(p, i);
        if (n < cap) { m[n].x = sx; m[n].y = sy; m[n].size = size; m[n].oam1 = oam1; n++; }
        if (sx < x0) x0 = sx;
        if (sy < y0) y0 = sy;
        if (sx + size > x1) x1 = sx + size;
        if (sy + size > y1) y1 = sy + size;
        if (!have_win) { *win = (oam1 & 0xe00) >> 9; have_win = true; }
    }
    if (!n) return 0;
    bb[0] = x0; bb[1] = y0; bb[2] = x1 - 1; bb[3] = y1 - 1;
    return n;
}

/* Second pass: which palette slot dominates each vertical band of the sprite.
 * The cartridge sprite is the ground truth for the team colours: shirt is the
 * torso band, shorts the hip band, skin the head band. */
static void band_colours(const Ppu *p, const HdsMatch *m, int n, const int bb[4],
                         unsigned win, uint32_t out[6])
{
    static const int band_edge[4] = { 22, 55, 72, 101 };
    int hist[4][16];
    memset(hist, 0, sizeof hist);
    const int bh = bb[3] - bb[1] + 1;
    if (bh < 4) return;
    const unsigned base = 0x80u + 16u * win;
    for (int k = 0; k < n; k++) {
        const unsigned oam1 = m[k].oam1;
        const unsigned adr = (oam1 & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
        const unsigned tile8 = oam1 & 0xff;
        const int size = m[k].size;
        for (int r = 0; r < size; r++) {
            const int gy = m[k].y + r;
            const int rel = ((gy - bb[1]) * 100) / bh;
            int band = 0;
            while (band < 3 && rel >= band_edge[band]) band++;
            for (int c = 0; c < size; c += 8) {
                const unsigned used_col = (oam1 & 0x4000) ? (unsigned)(size - 1 - c) : (unsigned)c;
                const unsigned t = (((tile8 >> 4) + (unsigned)(r >> 3)) << 4 |
                                    (((tile8 & 0xf) + (used_col >> 3)) & 0xf));
                const unsigned wa = (adr + t * 16u + (unsigned)(r & 7)) & 0x7fffu;
                const uint32_t plane = p->vram[wa] | (uint32_t)p->vram[(wa + 8) & 0x7fffu] << 16;
                for (int px = 0; px < 8; px++) {
                    const uint32_t bits = plane >> px;
                    const int idx = (int)(((bits >> 0) & 1) | ((bits >> 7) & 2) |
                                          ((bits >> 14) & 4) | ((bits >> 21) & 8));
                    if (idx) hist[band][idx]++;
                }
            }
        }
    }
    const int want[4] = { 1, 2, 3, 4 };   /* skin, shirt, shorts, legs */
    for (int b = 0; b < 4; b++) {
        int best = 0, bestn = 0;
        for (int i = 1; i < 16; i++)
            if (hist[b][i] > bestn) { bestn = hist[b][i]; best = i; }
        if (!bestn) continue;
        cgram_rgb(p->cgram[base + (unsigned)best], &out[want[b]]);
    }
}

/* Box-filtered blit of one sheet frame. Averaging the covered texels keeps a
 * 224x264 frame readable when it lands on a ~90x120 patch of a 4x buffer. */
static int blit_frame(uint32_t *hi, int hi_w, int hi_h,
                      const unsigned char *frame, const int bb[4],
                      const uint32_t rgb[6], int scale, int margin_left)
{
    const int sbx0 = g_sheet.bx0, sby0 = g_sheet.by0;
    const int sbx1 = g_sheet.bx1, sby1 = g_sheet.by1;
    const int fw = g_sheet.fw;
    const double nh = (double)(bb[3] - bb[1] + 1) * scale;      /* HD height of the character */
    const double sbh = (double)(sby1 - sby0 + 1);
    const double f = nh / sbh;                                   /* HD px per sheet px */
    const double scx = (sbx0 + sbx1 + 1) * 0.5;                  /* sheet bbox centre */
    const double xc = ((bb[0] + bb[2] + 1) * 0.5 + margin_left) * scale;
    const double y_base = (double)(bb[3] + 1) * scale;           /* feet on the native bottom */

    const double left   = xc - (scx - sbx0) * f;
    const double right  = xc + (sbx1 + 1 - scx) * f;
    const double top    = y_base - (sby1 + 1 - sby0) * f;
    const double bottom = y_base;
    int X0 = ifloor(left), X1 = iceil(right);
    int Y0 = ifloor(top),  Y1 = iceil(bottom);
    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 > hi_w) X1 = hi_w;
    if (Y1 > hi_h) Y1 = hi_h;
    int wrote = 0;
    for (int Y = Y0; Y < Y1; Y++) {
        const double sy0 = (Y - y_base) / f + (sby1 + 1);
        const double sy1 = (Y + 1 - y_base) / f + (sby1 + 1);
        int iy0 = ifloor(sy0), iy1 = iceil(sy1);
        if (iy0 < sby0) iy0 = sby0;
        if (iy1 > sby1 + 1) iy1 = sby1 + 1;
        if (iy1 <= iy0) continue;
        uint32_t *row = hi + (size_t)Y * (size_t)hi_w;
        for (int X = X0; X < X1; X++) {
            const double sx0 = (X - xc) / f + scx;
            const double sx1 = (X + 1 - xc) / f + scx;
            int ix0 = ifloor(sx0), ix1 = iceil(sx1);
            if (ix0 < sbx0) ix0 = sbx0;
            if (ix1 > sbx1 + 1) ix1 = sbx1 + 1;
            if (ix1 <= ix0) continue;
            unsigned r = 0, g = 0, b = 0, covered = 0, total = 0;
            for (int sy = iy0; sy < iy1; sy++) {
                const unsigned char *srow = frame + (size_t)sy * (size_t)fw;
                for (int sx = ix0; sx < ix1; sx++) {
                    total++;
                    const unsigned char v = srow[sx];
                    if (!v) continue;
                    const unsigned mat = v >> 4, shade = v & 15;
                    if (mat < 1 || mat > 6) continue;
                    const uint32_t c = rgb[mat];
                    const int k = 55 + (int)shade * 6;              /* 0.55 .. 1.45 */
                    r += (unsigned)(((c >> 16) & 0xff) * (unsigned)k / 100);
                    g += (unsigned)(((c >> 8) & 0xff) * (unsigned)k / 100);
                    b += (unsigned)((c & 0xff) * (unsigned)k / 100);
                    covered++;
                }
            }
            if (!total || covered * 2 < total) continue;
            const unsigned rr = r / covered, gg = g / covered, bb2 = b / covered;
            row[X] = 0xff000000u | (rr > 255 ? 255u : rr) << 16 |
                     (gg > 255 ? 255u : gg) << 8 | (bb2 > 255 ? 255u : bb2);
            wrote++;
        }
    }
    return wrote;
}

int issd_hdsprite_composite(const Ppu *ppu,
                            const uint32_t *native, int native_w, int native_h,
                            uint32_t *hi, int scale, int margin_left)
{
    (void)native; (void)native_w; (void)native_h;
    g_last_drawn = 0;
    if (!g_sheet.loaded || !ppu || !hi || scale <= 0) return 0;
    g_frame++;
    const int hi_w = native_w * scale, hi_h = native_h * scale;
    int drawn = 0;
    for (unsigned a = 0; a < g_actor_count; a++) {
        const HdsActor *ac = &g_actors[a];
        HdsMatch m[HDS_MAX_MATCH];
        int bb[4];
        unsigned win = 0;
        const int n = collect(ppu, ac, m, HDS_MAX_MATCH, bb, &win);
        if (!n) continue;
        const int w = bb[2] - bb[0] + 1, h = bb[3] - bb[1] + 1;
        if (w < 4 || h < 6) continue;
        /* Colours: the sprite's own palette is the ground truth, with the
         * sheet's kit as the fallback for a band the sprite leaves empty. */
        uint32_t rgb[7];
        rgb[1] = 0xC4946C;   /* skin   */
        rgb[2] = 0x1A3C98;   /* shirt  */
        rgb[3] = 0xF4F6FA;   /* shorts */
        rgb[4] = 0x1A3C98;   /* socks  */
        rgb[5] = 0x16161A;   /* boots  */
        rgb[6] = 0x1A1614;   /* dark   */
        band_colours(ppu, m, n, bb, win, rgb);
        rgb[5] = ((rgb[4] >> 16 & 0xff) * 35 / 100) << 16 |
                 ((rgb[4] >> 8 & 0xff) * 35 / 100) << 8 |
                  ((rgb[4] & 0xff) * 35 / 100);
        const unsigned dir = ac->dir % (unsigned)g_sheet.dirs;
        int k = (int)(ac->phase * (float)g_sheet.phases);
        if (k < 0) k = 0;
        if (k >= g_sheet.phases) k = g_sheet.phases - 1;
        const unsigned char *frame = g_sheet.data +
            ((size_t)dir * (size_t)g_sheet.phases + (size_t)k) *
            (size_t)g_sheet.fw * (size_t)g_sheet.fh;
        if (blit_frame(hi, hi_w, hi_h, frame, bb, rgb, scale, margin_left)) {
            drawn++;
            if (a == 0) {
                memcpy(g_last_bbox, bb, sizeof g_last_bbox);
                memcpy(g_last_colour, rgb + 1, sizeof g_last_colour);
            }
        }
    }
    g_last_drawn = drawn;
    if (g_frame % 180 == 1)
        fprintf(stderr, "[HDSprite] atores=%u desenhados=%d caixa=%d,%d %dx%d "
                        "cor camisa=%06X pele=%06X\n",
                g_actor_count, drawn,
                g_last_bbox[0], g_last_bbox[1],
                g_last_bbox[2] - g_last_bbox[0] + 1,
                g_last_bbox[3] - g_last_bbox[1] + 1,
                g_last_colour[1], g_last_colour[0]);
    return drawn;
}
