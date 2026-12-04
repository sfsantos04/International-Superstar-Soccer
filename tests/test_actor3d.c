/* test_actor3d.c - safety tests for the 3D actor path that replaces a player
 * sprite. Includes the implementation directly, the same way the running
 * animation atlas test does, so the static validation and blit can be driven
 * with hand-built geometry: no cartridge and no match required.
 *
 * Guards the exact failure that turned a device build black: a part whose tile
 * index points past the 0x180-word character block.
 *
 * Build+run: cc -std=c99 -O2 -I. -IISSDNative -Ideps/snesrecomp/runner/src \
 *            -o /tmp/test_actor3d tests/test_actor3d.c -lm && /tmp/test_actor3d
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../ISSDNative/issd_running.c"

/* paint_actor/enhance are not exercised here; the animation lookups would drag
 * in the cartridge script tables. Stub them out so the test only covers the
 * validation and blit that this file is about. */
bool issd_animation_running_pair(unsigned object, const uint8_t *ram,
                                 const uint8_t *rom, size_t size,
                                 uint16_t *current, uint16_t *next) {
    (void)object; (void)ram; (void)rom; (void)size; (void)current; (void)next;
    return false;
}

static int failures;

static void check(int cond, const char *what) {
    printf("  %s  %s\n", cond ? "PASS" : "FALHA", what);
    if (!cond) failures++;
}

/* canaries around the block catch a write that overshoots without a crash */
#define GUARD 64
static uint16_t guarded[GUARD + WORDS + GUARD];

static void guarded_reset(void) {
    for (int i = 0; i < GUARD; i++) guarded[i] = 0xDEAD;
    for (int i = 0; i < WORDS; i++) guarded[GUARD + i] = 0;
    for (int i = 0; i < GUARD; i++) guarded[GUARD + WORDS + i] = 0xBEEF;
}

static int canaries_intact(void) {
    for (int i = 0; i < GUARD; i++) if (guarded[i] != 0xDEAD) return 0;
    for (int i = 0; i < GUARD; i++) if (guarded[GUARD + WORDS + i] != 0xBEEF) return 0;
    return 1;
}

static void part(Geometry *g, int x, int y, unsigned tile, unsigned size, unsigned flags) {
    Part *p = &g->parts[g->count++];
    p->x = x; p->y = y; p->tile = tile; p->size = size; p->flags = flags;
}

int main(void) {
    static uint8_t idx[A3_W * A3_H];
    Geometry g;

    printf("actor3d: limites de tile e validacao de geometria\n");

    /* 1: geometria vazia */
    memset(&g, 0, sizeof g);
    check(!actor_geometry_ok(&g), "geometria vazia e recusada");

    /* 2: parte normal de 16x16 no tile 0 */
    memset(&g, 0, sizeof g);
    part(&g, 0, 0, 0, 16, 0);
    check(actor_geometry_ok(&g), "parte 16x16 no tile 0 e aceita");

    /* 3: tamanho invalido */
    memset(&g, 0, sizeof g);
    part(&g, 0, 0, 0, 17, 0);
    check(!actor_geometry_ok(&g), "tamanho 17 e recusado");

    /* 4: indice de tile que passa do bloco (o bug da tela preta) */
    memset(&g, 0, sizeof g);
    part(&g, 0, 0, WORDS, 16, 0);
    check(!actor_geometry_ok(&g), "tile >= WORDS e recusado");

    /* 5: parte grande cujo canto inferior estoura o bloco */
    memset(&g, 0, sizeof g);
    part(&g, 0, 0, WORDS - 100, 64, 0);
    check(!actor_geometry_ok(&g), "parte 64x64 que estoura o bloco e recusada");

    /* 6: coordenada absurda */
    memset(&g, 0, sizeof g);
    part(&g, -999, 0, 0, 16, 0);
    check(!actor_geometry_ok(&g), "x absurdo e recusado");

    /* 7: blit real, com canarios */
    memset(&g, 0, sizeof g);
    part(&g, 20, 20, 0, 32, 0);
    part(&g, 52, 20, 32, 32, 0);
    memset(idx, 3, sizeof idx);
    guarded_reset();
    int wrote = actor_blit(&g, idx, guarded + GUARD);
    check(wrote == 1, "blit escreve quando ha geometria valida");
    check(canaries_intact(), "blit nao escreve fora do bloco");

    /* 8: blit com canvas vazio nao escreve nada */
    memset(idx, 0, sizeof idx);
    guarded_reset();
    check(actor_blit(&g, idx, guarded + GUARD) == 0, "canvas vazio nao escreve");
    check(canaries_intact(), "canvas vazio nao toca os canarios");

    /* 9: indice no limite ainda e seguro */
    memset(&g, 0, sizeof g);
    part(&g, 0, 0, WORDS - 16, 16, 0);
    memset(idx, 1, sizeof idx);
    guarded_reset();
    actor_blit(&g, idx, guarded + GUARD);
    check(canaries_intact(), "tile no limite superior nao estoura o bloco");

    /* 10: o ator renderiza e produz pixels */
    static a3_actor actor;
    static unsigned char rgba[A3_W * A3_H * 4];
    static const unsigned char kit[3][3] = {{32,74,168},{236,240,246},{32,74,168}};
    static const float light[3] = {-0.42f, 0.62f, -0.66f};
    actor3d_init(&actor, kit);
    actor3d_render(&actor, 0.25f, 1.2f, light, rgba);
    int opaque = 0;
    for (int i = 0; i < A3_W * A3_H; i++) if (rgba[i*4+3]) opaque++;
    printf("  ator: %d pixels opacos de %d (%.1f%%)\n", opaque, A3_W*A3_H,
           100.0 * opaque / (A3_W * A3_H));
    check(opaque > A3_W * A3_H / 8, "ator cobre area plausivel (nao vazio, nao cheio)");

    printf("%s: %d falha(s)\n", failures ? "FALHOU" : "OK", failures);
    return failures ? 1 : 0;
}
