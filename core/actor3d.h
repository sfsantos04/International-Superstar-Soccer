#ifndef ACTOR3D_H
#define ACTOR3D_H
/* Engine-side 3D actor that replaces a player sprite.
 * No allocation, no global state: the caller owns the storage. */
#include <stddef.h>

#define A3_W 80
#define A3_H 80
#define A3_MAXBONES 14

typedef struct { float m[3][3]; float t[3]; } a3_xform;
typedef struct { int parent; float pivot[3]; a3_xform pose; } a3_bone;

typedef struct a3_actor {
    int   boxes;
    float verts[80][3];
    int   box_part[10];
    unsigned char box_rgb[10][3];
    a3_bone bones[A3_MAXBONES];
    int   bone_count;
    a3_xform world[A3_MAXBONES];
} a3_actor;

void actor3d_init(a3_actor *a, const unsigned char kit[3][3]);
void actor3d_render(a3_actor *a, float phase, float facing,
                    const float light[3], unsigned char *rgba);
int  actor3d_width(void);
int  actor3d_height(void);
#endif
