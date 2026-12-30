/* test_hdsprite.c - the HD player sprite path, driven without a cartridge.
 *
 * Includes the module directly (same pattern as test_actor3d.c) and builds a
 * synthetic PPU: one actor block whose tiles are pointed at by OAM entries,
 * a CGRAM window with a known colour, and an already-scaled output buffer.
 * What has to hold for a device build to be safe:
 *   - a missing or broken sheet leaves the frame untouched;
 *   - the actor's screen box comes from the OAM entries of its own block;
 *   - the colours come from that sprite's palette, not from a hardcoded kit;
 *   - out-of-screen actors never write outside the buffer.
 *
 * Build+run: cc -std=c99 -O2 -Wall -Wextra -I. -IISSDNative \
 *   -Ideps/snesrecomp/runner/src -Ideps/snesrecomp/runner/src/snes \
 *   -o /tmp/test_hdsprite tests/test_hdsprite.c -lm
 *   /tmp/test_hdsprite hdsheet/hdsprites.dat
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snes/ppu.h"
#include "../ISSDNative/issd_hdsprite.c"

static int failures;
static void check(int cond, const char *what)
{
    if (!cond) { failures++; printf("FAIL %s\n", what); }
    else printf("ok   %s\n", what);
}

#define W 256
#define H 224
#define SCALE 4
#define GUARD 256

/* Write one 8x8 4bpp tile whose every pixel has palette index `idx`. */
static void fill_tile(Ppu *p, unsigned word_adr, unsigned idx)
{
    for (unsigned row = 0; row < 8; row++) {
        uint16_t p01 = 0, p23 = 0;
        for (unsigned col = 0; col < 8; col++) {
            const unsigned bit = 7u - col;
            if (idx & 1) p01 |= (uint16_t)(1u << bit);
            if (idx & 2) p01 |= (uint16_t)(1u << (bit + 8));
            if (idx & 4) p23 |= (uint16_t)(1u << bit);
            if (idx & 8) p23 |= (uint16_t)(1u << (bit + 8));
        }
        p->vram[(word_adr + row) & 0x7FFF] = p01;
        p->vram[(word_adr + row + 8) & 0x7FFF] = p23;
    }
}

/* One 16x16 sprite made of four tiles, all pixels index `idx`. */
static void fill_sprite(Ppu *p, unsigned tile, unsigned idx)
{
    fill_tile(p, (0x6000u + tile * 16u), idx);
    fill_tile(p, (0x6000u + (tile + 1u) * 16u), idx);
    fill_tile(p, (0x6000u + (tile + 16u) * 16u), idx);
    fill_tile(p, (0x6000u + (tile + 17u) * 16u), idx);
}

static void add_oam(Ppu *p, int slot, int x, int y, unsigned tile)
{
    p->oam[slot * 2] = (uint16_t)((y << 8) | (x & 0xff));
    p->oam[slot * 2 + 1] = (uint16_t)(tile & 0xff);      /* window 0, no flips */
    p->highOam[slot >> 2] = (uint8_t)(p->highOam[slot >> 2] | (2u << ((slot & 3) * 2)));
    if (x >= 256)
        p->highOam[slot >> 2] = (uint8_t)(p->highOam[slot >> 2] | (1u << ((slot & 3) * 2)));
}

int main(int argc, char **argv)
{
    const char *sheet = argc > 1 ? argv[1] : "hdsheet/hdsprites.dat";

    Ppu *ppu = (Ppu *)calloc(1, sizeof(Ppu));
    check(ppu != NULL, "ppu alocado");
    ppu->obsel = 3;              /* objSize 0 (8/16), objTileAdr1 = 0x6000 words */
    ppu->extraRightCur = 0;
    for (int i = 0; i < 256; i++) ppu->cgram[i] = 0;

    /* Palette window 0 (CGRAM 0x80..0x8f): index 4 is a known teal. */
    ppu->cgram[0x80 + 4] = (uint16_t)((2) | (28 << 5) | (12 << 10));

    /* Actor block 1 -> word 0x6010, 0x180 words (24 tiles). Slots 0x6010..0x618f. */
    const unsigned block = 0x6010;
    fill_sprite(ppu, 1, 4);      /* 16x16 at y = 100 */
    fill_sprite(ppu, 3, 4);      /* 16x16 at y = 116 */
    add_oam(ppu, 0, 40, 100, 1);
    add_oam(ppu, 1, 40, 116, 3);

    const int hi_w = W * SCALE, hi_h = H * SCALE;
    const size_t total = (size_t)hi_w * (size_t)hi_h + 2 * GUARD;
    uint32_t *buf = (uint32_t *)malloc(total * sizeof(uint32_t));
    check(buf != NULL, "buffer alocado");
    for (size_t i = 0; i < total; i++) buf[i] = 0xDEADBEEFu;
    uint32_t *hi = buf + GUARD;

    /* 1. No sheet: nothing may be written, whatever is noted. */
    issd_hdsprite_begin_frame();
    issd_hdsprite_note_actor(block, 0, 0.3f);
    check(issd_hdsprite_composite(ppu, NULL, W, H, hi, SCALE, 0) == 0,
          "sem folha: compositor nao desenha");
    int untouched = 1;
    for (size_t i = 0; i < (size_t)hi_w * (size_t)hi_h; i++)
        if (hi[i] != 0xDEADBEEFu) { untouched = 0; break; }
    check(untouched, "sem folha: framebuffer intacto");
    check(!issd_hdsprite_active(), "sem folha: inativo");

    /* 2. A file that is not a sheet is rejected, and the module stays off. */
    check(!issd_hdsprite_load("/nonexistent/hdsprites.dat"), "arquivo ausente recusado");
    check(!issd_hdsprite_active(), "continua inativo depois de falhar");

    /* 3. Real sheet: geometry and payload sanity. */
    if (!issd_hdsprite_load(sheet)) {
        printf("FAIL folha nao carregou: %s\n", sheet);
        return 1;
    }
    check(issd_hdsprite_active(), "folha carregada");
    check(issd_hdsprite_frame_width() == 224 && issd_hdsprite_frame_height() == 264,
          "quadro 224x264");
    check(issd_hdsprite_directions() == 8 && issd_hdsprite_phases() == 6,
          "8 direcoes x 6 fases");
    size_t opaque = 0, bad = 0;
    for (size_t i = 0; i < g_sheet.size; i++) {
        const unsigned char v = g_sheet.data[i];
        if (!v) continue;
        opaque++;
        if ((v >> 4) < 1 || (v >> 4) > 6) bad++;
    }
    printf("     payload: %zu bytes, %zu opacos (%.1f%%), %zu materiais invalidos\n",
           g_sheet.size, opaque, 100.0 * (double)opaque / (double)g_sheet.size, bad);
    check(bad == 0, "todo pixel opaco tem material 1..6");
    check(opaque > g_sheet.size / 10, "folha tem conteudo visivel");

    /* 4. Composite: box from the OAM entries, colours from the palette. */
    for (size_t i = 0; i < (size_t)hi_w * (size_t)hi_h; i++) hi[i] = 0xDEADBEEFu;
    issd_hdsprite_begin_frame();
    issd_hdsprite_note_actor(block, 0, 0.3f);
    int drawn = issd_hdsprite_composite(ppu, NULL, W, H, hi, SCALE, 0);
    printf("     desenhados=%d\n", drawn);
    check(drawn == 1, "um ator desenhado");
    int bb[4];
    issd_hdsprite_last_bbox(bb);
    printf("     caixa: %d,%d .. %d,%d\n", bb[0], bb[1], bb[2], bb[3]);
    check(bb[0] == 40 && bb[1] == 100 && bb[2] == 55 && bb[3] == 131,
          "caixa igual as entradas de OAM do bloco (40,100)-(55,131)");
    uint32_t cols[6];
    issd_hdsprite_last_colours(cols);
    const uint32_t teal = ((uint32_t)((2 << 3) | (2 >> 2)) << 16) |
                          ((uint32_t)((28 << 3) | (28 >> 2)) << 8) |
                           (uint32_t)((12 << 3) | (12 >> 2));
    printf("     pele=%06X camisa=%06X calcao=%06X meia=%06X (esperado %06X)\n",
           cols[0], cols[1], cols[2], cols[3], teal);
    check(cols[0] == teal && cols[1] == teal && cols[2] == teal && cols[3] == teal,
          "cores vindas da janela de paleta do sprite");

    int inside = 0, changed = 0;
    for (int y = 0; y < hi_h; y++)
        for (int x = 0; x < hi_w; x++) {
            const uint32_t v = hi[(size_t)y * hi_w + x];
            if (v == 0xDEADBEEFu) continue;
            changed++;
            if (x >= 40 * SCALE - 24 && x <= 56 * SCALE + 24 &&
                y >= 100 * SCALE - 24 && y <= 132 * SCALE + 24) inside++;
        }
    printf("     pixels escritos=%d, dentro da caixa ampliada=%d\n", changed, inside);
    check(changed > 200, "escreveu pixels do ator");
    check(inside == changed, "nada escrito longe da caixa nativa do ator");

    int guard_ok = 1;
    for (size_t i = 0; i < GUARD; i++)
        if (buf[i] != 0xDEADBEEFu || buf[GUARD + (size_t)hi_w * (size_t)hi_h + i] != 0xDEADBEEFu)
            guard_ok = 0;
    check(guard_ok, "canarios antes e depois do buffer intactos");

    /* 5. Actor partially off screen: no write outside the buffer, no crash. */
    for (size_t i = 0; i < (size_t)hi_w * (size_t)hi_h; i++) hi[i] = 0xDEADBEEFu;
    ppu->oam[0] = (uint16_t)((4 << 8) | 250);      /* y = 4, x = 250 -> colado na borda */
    ppu->oam[2] = (uint16_t)((220 << 8) | 250);    /* y = 220, x = 250 -> fora */
    issd_hdsprite_begin_frame();
    issd_hdsprite_note_actor(block, 5, 0.9f);
    drawn = issd_hdsprite_composite(ppu, NULL, W, H, hi, SCALE, 0);
    check(drawn == 1, "ator na borda ainda desenha o que cabe");
    guard_ok = 1;
    for (size_t i = 0; i < GUARD; i++)
        if (buf[i] != 0xDEADBEEFu || buf[GUARD + (size_t)hi_w * (size_t)hi_h + i] != 0xDEADBEEFu)
            guard_ok = 0;
    check(guard_ok, "borda: canarios intactos");

    /* 6. A note that matches no OAM entry draws nothing. */
    issd_hdsprite_begin_frame();
    issd_hdsprite_note_actor(0x7100, 0, 0.1f);
    check(issd_hdsprite_composite(ppu, NULL, W, H, hi, SCALE, 0) == 0,
          "bloco sem OAM nao desenha");

    issd_hdsprite_close();
    free(buf);
    free(ppu);
    printf("%s (%d falhas)\n", failures ? "FALHOU" : "passed", failures);
    return failures ? 1 : 0;
}
