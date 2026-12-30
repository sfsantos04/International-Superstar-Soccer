#include "issd_running.h"
#include "issd_animation.h"
#include "snes/ppu.h"
#include "../core/actor3d.h"
#include "issd_hdsprite.h"
#include <stdio.h>
#include <stdbool.h>
#include <string.h>

enum { SIDE=80, CENTER=40, LEGS=30, WORDS=0x180, MAX_PARTS=16 };
typedef struct { int x,y; unsigned tile,size,flags; } Part;
typedef struct { Part parts[MAX_PARTS]; unsigned count; } Geometry;
static Ppu *owner;
static unsigned g_actor_phase;
static uint16_t original_vram[0x8000];
static unsigned word(const uint8_t *p, unsigned a) { return p[a]|(unsigned)p[a+1]<<8; }
static const uint8_t *span(const uint8_t *rom,size_t size,unsigned address,unsigned n) {
    unsigned a=address&65535;
    if (!rom || a<0x8000 || n>0x10000u-a) return NULL;
    size_t offset=((address>>16)&127)*0x8000u+(a&0x7fff);
    return offset<=size && n<=size-offset ? rom+offset : NULL;
}
static bool owned_tile(unsigned t) { return t<8 || (t>=16 && t<23); }
static unsigned pixel(const uint16_t *tiles,unsigned tile,unsigned x,unsigned y) {
    unsigned t=tile+(x>>3)+(y>>3)*16;
    if (!owned_tile(t)) return 0;
    const uint16_t *p=tiles+t*16+(y&7);
    unsigned bit=7-(x&7);
    return (p[0]>>bit&1)|((p[0]>>(bit+8)&1)<<1)|
           ((p[8]>>bit&1)<<2)|((p[8]>>(bit+8)&1)<<3);
}
static void put_pixel(uint16_t *tiles,unsigned tile,unsigned x,unsigned y,unsigned c) {
    unsigned t=tile+(x>>3)+(y>>3)*16;
    if (!owned_tile(t)) return;
    uint16_t *p=tiles+t*16+(y&7);
    unsigned mask=1u<<(7-(x&7));
    for (unsigned plane=0;plane<4;plane++) {
        unsigned shift=(plane&1)*8, index=(plane/2)*8;
        p[index]=(uint16_t)((p[index]&~(mask<<shift))|((c>>plane&1)*mask<<shift));
    }
}
static bool geometry(const uint8_t *ram,const uint8_t *rom,size_t size,
                     uint16_t descriptor,Geometry *g) {
    const uint8_t *desc=span(rom,size,0x820000u|descriptor,9);
    if (!desc) return false;
    unsigned pose=word(desc,0), count;
    const uint8_t *packed=NULL;
    if (pose&0x8000) {
        packed=span(rom,size,0x880000u|pose,1);
        if (!packed) return false;
        count=packed[0]; packed=span(rom,size,0x880000u|pose,1+count*4);
        if (!packed) return false;
    } else {
        if (!pose || pose>=0xa000) return false;
        count=ram[pose];
        if (pose+count*2>0xa000) return false;
    }
    if (!count || count>MAX_PARTS) return false;
    g->count=0;
    for (unsigned i=0;i<count;i++) {
        int dx,dy; unsigned tile,flags; bool large;
        if (packed) {
            const uint8_t *p=packed+1+i*4;
            dy=(int8_t)p[0]; dx=(int8_t)p[1]; tile=p[2]; flags=p[3];
            large=(flags&0x10)!=0;
        } else {
            unsigned a=pose+i*2;
            dx=(int16_t)word(ram,0x2000+a); dy=(int16_t)word(ram,0x4000+a);
            tile=ram[0x6000+a]; flags=ram[0x6001+a]; large=(ram[a+1]&0x80)!=0;
        }
        /* Number/jersey overlays and shared hair/shadow tiles stay authored.
         * The hardware owns flipping, palette, depth and all OAM positions. */
        if (!owned_tile(tile)) continue;
        if (flags&1) return false; /* This part would select the other OBJ bank. */
        unsigned pixels=large ? 16 : 8;
        Part p={CENTER+dx-(int)pixels/2,CENTER+dy-(int)pixels/2,tile,pixels,flags};
        if (p.x<0 || p.y<0 || p.x+(int)pixels>SIDE || p.y+(int)pixels>SIDE) return false;
        g->parts[g->count++]=p;
    }
    return g->count!=0;
}
static bool next_tiles(const uint8_t *rom,size_t size,uint16_t descriptor,uint16_t *tiles) {
    const uint8_t *d=span(rom,size,0x820000u|descriptor,9);
    if (!d) return false;
    unsigned address=d[2]|(unsigned)d[3]<<8|(unsigned)d[4]<<16;
    memset(tiles,0,WORDS*sizeof(*tiles));
    for (unsigned row=0;row<2;row++) {
        const uint8_t *header=span(rom,size,address,2);
        if (!header) return false;
        unsigned len=word(header,0);
        if (!len || len>0x100 || (len&31)) return false;
        const uint8_t *data=span(rom,size,address+2,len);
        if (!data) return false;
        for (unsigned j=0;j<len;j+=2) tiles[row*0x100+j/2]=(uint16_t)word(data,j);
        address+=2+len;
    }
    return true;
}
static void canvas(const Geometry *g,const uint16_t *tiles,uint8_t image[SIDE][SIDE]) {
    memset(image,0,SIDE*SIDE);
    /* Lower numbered pieces have OAM priority, exactly as the native actor. */
    for (unsigned i=g->count;i>0;i--) {
        const Part *p=&g->parts[i-1];
        for (unsigned y=0;y<p->size;y++) for (unsigned x=0;x<p->size;x++) {
            unsigned tx=p->flags&0x40 ? p->size-1-x : x;
            unsigned ty=p->flags&0x80 ? p->size-1-y : y;
            unsigned c=pixel(tiles,p->tile,tx,ty);
            if (c) image[p->y+y][p->x+x]=(uint8_t)c;
        }
    }
}
static void project(const uint8_t a[SIDE][SIDE],const uint8_t b[SIDE][SIDE],
                    const uint8_t coverage[SIDE][SIDE],uint8_t out[SIDE][SIDE],
                    bool reverse) {
    for (int y=LEGS;y<SIDE;y++) for (int x=0;x<SIDE;x++) {
        unsigned c=a[y][x];
        if (!c) continue;
        int bx=x,by=y,best=33;
        /* Match the same palette ink locally, then place it at the midpoint.
         * Integer, palette-indexed motion creates crisp new leg poses rather
         * than blending colours or changing the original action clock. */
        for (int dy=-4;dy<=4;dy++) for (int dx=-4;dx<=4;dx++) {
            int nx=x+dx,ny=y+dy,distance=dx*dx+dy*dy;
            if (nx>=0 && nx<SIDE && ny>=LEGS && ny<SIDE &&
                b[ny][nx]==c && distance<best) { bx=nx;by=ny;best=distance; }
        }
        if (reverse && best==33) continue;
        unsigned mx=(unsigned)(x+bx)/2,my=(unsigned)(y+by)/2;
        /* New pixels cannot escape the native sprite rectangles. Keep a
         * matched limb inside its authored footprint instead of cutting it. */
        if (!coverage[my][mx]) {
            mx=(unsigned)(reverse ? bx : x);
            my=(unsigned)(reverse ? by : y);
        }
        if (coverage[my][mx]) out[my][mx]=(uint8_t)c;
    }
}
/* Per-pixel projection can split thin limbs into gaps and floating specks.
 * Close one-pixel gaps bridged by the same ink, then drop pixels with no
 * inked neighbour at all. Both passes stay inside the authored footprint. */
static void tidy(uint8_t mid[SIDE][SIDE],const uint8_t coverage[SIDE][SIDE]) {
    uint8_t out[SIDE][SIDE];
    memcpy(out,mid,sizeof(out));
    for (int y=LEGS;y<SIDE-1;y++) for (int x=1;x<SIDE-1;x++) {
        if (mid[y][x] || !coverage[y][x]) continue;
        unsigned l=mid[y][x-1],r=mid[y][x+1],u=y>LEGS ? mid[y-1][x] : 0,d=mid[y+1][x];
        if (l && l==r) out[y][x]=(uint8_t)l;
        else if (u && u==d) out[y][x]=(uint8_t)u;
    }
    memcpy(mid,out,sizeof(out));
    for (int y=LEGS;y<SIDE;y++) for (int x=0;x<SIDE;x++) {
        if (!mid[y][x]) continue;
        bool alone=true;
        for (int dy=-1;dy<=1 && alone;dy++) for (int dx=-1;dx<=1;dx++) {
            int nx=x+dx,ny=y+dy;
            if ((dx||dy) && nx>=0 && nx<SIDE && ny>=0 && ny<SIDE && mid[ny][nx]) { alone=false; break; }
        }
        if (alone) out[y][x]=0;
    }
    memcpy(mid,out,sizeof(out));
}
static bool enhance(Ppu *ppu,const uint8_t *ram,unsigned object,
                     const uint8_t *rom,size_t size) {
    uint16_t from,to;
    if (!issd_animation_running_pair(object,ram,rom,size,&from,&to)) return false;
    unsigned base=0x6000+(word(ram,object+2)&0x1ff)*16;
    if (base+WORDS>0x8000) return false;
    Geometry current,next;
    uint16_t source[WORDS],target[WORDS];
    uint8_t a[SIDE][SIDE],b[SIDE][SIDE],mid[SIDE][SIDE],coverage[SIDE][SIDE]={0};
    if (!geometry(ram,rom,size,from,&current) || !geometry(ram,rom,size,to,&next) ||
        !next_tiles(rom,size,to,target)) return false;
    memcpy(source,ppu->vram+base,sizeof(source));
    canvas(&current,source,a); canvas(&next,target,b);
    memcpy(mid,a,sizeof(mid)); memset(mid+LEGS,0,(SIDE-LEGS)*SIDE);
    for (unsigned i=0;i<current.count;i++) {
        const Part *p=&current.parts[i];
        for (unsigned y=0;y<p->size;y++) for (unsigned x=0;x<p->size;x++) {
            unsigned tx=p->flags&0x40 ? p->size-1-x : x;
            unsigned ty=p->flags&0x80 ? p->size-1-y : y;
            if (owned_tile(p->tile+(tx>>3)+(ty>>3)*16)) coverage[p->y+y][p->x+x]=1;
        }
    }
    project(a,b,coverage,mid,false); project(b,a,coverage,mid,true);
    tidy(mid,coverage);
    for (unsigned i=0;i<current.count;i++) {
        const Part *p=&current.parts[i];
        for (unsigned y=0;y<p->size;y++) for (unsigned x=0;x<p->size;x++) {
            if (p->y+(int)y<LEGS) continue;
            unsigned tx=p->flags&0x40 ? p->size-1-x : x;
            unsigned ty=p->flags&0x80 ? p->size-1-y : y;
            put_pixel(source,p->tile,tx,ty,mid[p->y+y][p->x+x]);
        }
    }
    if (!memcmp(source,ppu->vram+base,sizeof(source))) return false;
    if (!owner) { owner=ppu; memcpy(original_vram,ppu->vram,sizeof(original_vram)); }
    memcpy(ppu->vram+base,source,sizeof(source));
    return true;
}
/* A descriptor read from the wrong cartridge, or from a non-player object,
 * yields parts whose tile indices run past the 0x180-word block; writing those
 * corrupts whatever follows the block in memory. Validate before touching VRAM. */
static bool actor_geometry_ok(const Geometry *g) {
    if (!g || !g->count || g->count > MAX_PARTS) return false;
    for (unsigned i = 0; i < g->count; i++) {
        const Part *q = &g->parts[i];
        if (q->size != 8 && q->size != 16 && q->size != 32 && q->size != 64) return false;
        if (q->x < -64 || q->y < -64 || q->x > 128 || q->y > 128) return false;
        unsigned edge = (q->size - 1) >> 3;
        if (q->tile + edge + edge * 16 >= WORDS) return false;
    }
    return true;
}

/* Writes the actor canvas into the tiles the geometry names. Returns true when
 * at least one pixel landed. Never writes outside source[WORDS]. */
static bool actor_blit(const Geometry *g, const uint8_t *idx, uint16_t *source) {
    bool wrote = false;
    for (unsigned i = 0; i < g->count; i++) {
        const Part *p = &g->parts[i];
        for (unsigned y = 0; y < p->size; y++) {
            int cy = p->y + (int)y;
            if (cy < 0 || cy >= A3_H) continue;
            for (unsigned x = 0; x < p->size; x++) {
                int cx = p->x + (int)x;
                if (cx < 0 || cx >= A3_W) continue;
                unsigned tx = p->flags & 0x40 ? p->size - 1 - x : x;
                unsigned ty = p->flags & 0x80 ? p->size - 1 - y : y;
                uint8_t c = idx[cy * A3_W + cx];
                if (!c) continue;
                unsigned t = p->tile + (tx >> 3) + (ty >> 3) * 16;
                if (t >= WORDS) continue;
                put_pixel(source, t, tx & 7, ty & 7, c);
                wrote = true;
            }
        }
    }
    return wrote;
}

/* --------- replacement of a player sprite with the 3D actor ------------
 * The layout is not guessed: every part of the player's own geometry already
 * carries (x,y,tile,size), so the actor's canvas is written back through the
 * exact same tile formula the port uses to read it. */

/* First sprite palette window. ISS keeps the player palette here; if the squad
 * shows the wrong colours on device, this is the constant to move. */
#define ACTOR_PALETTE_BASE 128

static uint8_t g_actor_index[20];      /* quantised colour -> 4bpp slot 0..15 */
static bool    g_actor_palette_ready;

static void actor_build_palette(const Ppu *p) {
    static const unsigned char base[5][3] = {
        { 32,  74, 168},   /* shirt  */
        {236, 240, 246},   /* shorts */
        { 32,  74, 168},   /* socks  */
        {200, 160, 130},   /* skin   */
        { 22,  24,  30}    /* boots  */
    };
    static const float shade[4] = {1.00f, 0.86f, 0.72f, 0.58f};
    for (int c = 0; c < 5; c++) {
        for (int s = 0; s < 4; s++) {
            int r = (int)(base[c][0] * shade[s]);
            int g = (int)(base[c][1] * shade[s]);
            int b = (int)(base[c][2] * shade[s]);
            /* Sprites are 4bpp: the tile pixel is 0..15 and the palette window
             * is chosen by the OAM entry, so the index must be a slot inside
             * one 16-colour window, never a global CGRAM index. */
            int best = 0, bestd = 1 << 30;
            for (int i = 0; i < 16; i++) {
                int gi = ACTOR_PALETTE_BASE + i;
                unsigned e = p->cgram[gi];
                int pr = (e & 31) << 3, pg = ((e >> 5) & 31) << 3, pb = ((e >> 10) & 31) << 3;
                int d = (pr-r)*(pr-r) + (pg-g)*(pg-g) + (pb-b)*(pb-b);
                if (d < bestd) { bestd = d; best = i; }
                (void)gi;
            }
            g_actor_index[c * 4 + s] = (uint8_t)best;
        }
    }
    g_actor_palette_ready = true;
}

static unsigned actor_quantise(const unsigned char *rgb) {
    static const unsigned char base[5][3] = {
        { 32,  74, 168}, {236, 240, 246}, { 32,  74, 168},
        {200, 160, 130}, { 22,  24,  30}
    };
    int best = 0, bestd = 1 << 30;
    for (int c = 0; c < 5; c++) {
        int d = (rgb[0]-base[c][0])*(rgb[0]-base[c][0]) +
                (rgb[1]-base[c][1])*(rgb[1]-base[c][1]) +
                (rgb[2]-base[c][2])*(rgb[2]-base[c][2]);
        if (d < bestd) { bestd = d; best = c; }
    }
    /* shading level from luminance, so the actor keeps its volume */
    int lum = (rgb[0] * 30 + rgb[1] * 59 + rgb[2] * 11) / 100;
    int bl = base[best][0] * 30 / 100 + base[best][1] * 59 / 100 + base[best][2] * 11 / 100;
    int level = bl > 0 ? (lum * 100) / bl : 100;
    int s = level >= 96 ? 0 : level >= 82 ? 1 : level >= 68 ? 2 : 3;
    return g_actor_index[best * 4 + s];
}

/* Standard 65816-game direction numbering: 0 = north (up the screen, away from
 * the camera), increasing clockwise. The actor faces the camera at facing 0, so
 * north is half a turn. Flip this single constant if the whole squad runs
 * backwards on device. */
#define ACTOR_DIR_NORTH_IS_PI 1

static bool paint_actor(Ppu *ppu, const uint8_t *ram, unsigned object,
                        const uint8_t *rom, size_t size) {
    uint16_t from, to;
    if (!issd_animation_running_pair(object, ram, rom, size, &from, &to)) return false;
    Geometry g;
    if (!geometry(ram, rom, size, from, &g) || !actor_geometry_ok(&g)) return false;
    unsigned base = 0x6000 + (word(ram, object + 2) & 0x1ff) * 16;
    if (base + WORDS > 0x8000) return false;

    if (!g_actor_palette_ready) actor_build_palette(ppu);

    /* Direction and animation clock come from the object record itself, so the
     * stride matches the game's instead of free-running. */
    unsigned dir = word(ram, object + 0x2e) & 7;
    float facing = (ACTOR_DIR_NORTH_IS_PI ? 3.14159265f : 0.0f) +
                   (float)dir * (6.28318530718f / 8.0f);
    unsigned timer = word(ram, object + 0x16);
    unsigned duration = word(ram, object + 0x18) & 0x7fffu;
    float phase = duration ? (float)timer / (float)duration : 0.0f;
    if (phase < 0.0f) phase = 0.0f;
    if (phase >= 1.0f) phase -= (float)(int)phase;

    static unsigned char canvas4[A3_W * A3_H * 4];
    static uint8_t idx[A3_W * A3_H];
    static a3_actor actor;
    static bool actor_ready;
    static const unsigned char kit[3][3] = {{32,74,168},{236,240,246},{32,74,168}};
    if (!actor_ready) { actor3d_init(&actor, kit); actor_ready = true; }
    static const float light[3] = {-0.42f, 0.62f, -0.66f};

    actor3d_render(&actor, phase, facing, light, canvas4);
    for (int i = 0; i < A3_W * A3_H; i++)
        idx[i] = canvas4[i*4+3] ? (uint8_t)actor_quantise(&canvas4[i*4]) : 0;

    static uint16_t source[WORDS];
    memcpy(source, ppu->vram + base, sizeof source);
    bool wrote = actor_blit(&g, idx, source);
    if (!wrote) return false;
    if (!owner) { owner = ppu; memcpy(original_vram, ppu->vram, sizeof original_vram); }
    memcpy(ppu->vram + base, source, sizeof source);
    return true;
}

unsigned issd_running_begin(Ppu *ppu, const uint8_t *ram,
                            const uint8_t *rom, size_t rom_size) {
    if (owner) issd_running_end(owner);
    if (!ppu || !ram || !rom || (ppu->obsel>>5)!=0 || (ppu->obsel&7)!=3 ||
        (word(ram,0x32)!=3 && word(ram,0x32)!=6) || word(ram,0x70)!=8 ||
        !word(ram,0x50) || (ppu->bgmode&0xf7)!=1 ||
        ppu->bgXsc[0]!=3 || ppu->bgXsc[1]!=0x13) return 0;
    unsigned count=0;
    g_actor_phase++;

    for (unsigned object=0x600;object<0x1b00;object+=0x100) {
        if (object==0x1000 || !word(ram,object)) continue;
        if (issd_hdsprite_active()) {
            /* HD sprites: do not repaint the tiles. The PPU keeps drawing the
             * cartridge sprite (which is also the fallback if the overlay
             * cannot be placed); the sheet is blitted over the scaled frame. */
            unsigned block = 0x6000 + (word(ram, object + 2) & 0x1ff) * 16;
            if (block + WORDS <= 0x8000) {
                unsigned dir = word(ram, object + 0x2e) & 7;
                unsigned timer = word(ram, object + 0x16);
                unsigned duration = word(ram, object + 0x18) & 0x7fffu;
                float phase = duration ? (float)timer / (float)duration : 0.0f;
                issd_hdsprite_note_actor(block, dir, phase);
                count++;
            }
            continue;
        }
        if (paint_actor(ppu,ram,object,rom,rom_size)) { count++; continue; }
        if (enhance(ppu,ram,object,rom,rom_size)) count++;
    }
    if (g_actor_phase % 60 == 1 && !issd_hdsprite_active())
        fprintf(stderr, "[Actor3D] objetos pintados: %u\n", count);
    return count;
}
void issd_running_end(Ppu *ppu) {
    if (!ppu || owner!=ppu) return;
    memcpy(ppu->vram,original_vram,sizeof(original_vram));
    owner=NULL;
}
