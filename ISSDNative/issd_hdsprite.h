#ifndef ISSD_HDSPRITE_H
#define ISSD_HDSPRITE_H

#include <stdbool.h>
#include <stdint.h>

/* Internal upscale the sheet is authored for: the frames are 4x the cartridge
 * sprite box, so the frame must be composited at 4x to be drawn at 1:1. */
#define ISSD_HDSPRITE_SCALE 4

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Ppu Ppu;

/* HD player sprites.
 *
 * The cartridge draws a 4bpp sprite of about 24x32 pixels out of 8x8 and
 * 16x16 pieces. Instead of repainting those tiles (which can never exceed the
 * tile budget), a pre-rendered sheet -- 8 facing directions x N animation
 * phases at 4x the sprite box -- is blitted into the frame *after* the PPU has
 * drawn and the frame has been scaled, the same place the background HD pack
 * composites. Nothing about the cartridge is modified: gameplay, collisions and
 * the sprite clock are still the game's.
 *
 * The sheet is produced by tools/hdsheet.py (rigged model rendered offline) and
 * stores a material class and a shade level per pixel, so each actor is tinted
 * with the team colours taken from its own sprite palette window (CGRAM).
 */

/* Load the sheet. Returns false (and stays inactive) when the file is missing
 * or not in the HDS1 format, which is the safe path: the game then shows its
 * own sprites. */
bool issd_hdsprite_load(const char *path);
void issd_hdsprite_close(void);
bool issd_hdsprite_active(void);

/* Sheet geometry, 0 when inactive. */
int  issd_hdsprite_frame_width(void);
int  issd_hdsprite_frame_height(void);
int  issd_hdsprite_directions(void);
int  issd_hdsprite_phases(void);

/* Per frame: clear the actor list, then record each player the game is about
 * to draw. `block` is the VRAM word address of that actor's character block
 * (the same value issd_running.c writes tiles to), `dir` 0..7, `phase` 0..1. */
void issd_hdsprite_begin_frame(void);
void issd_hdsprite_note_actor(unsigned block, unsigned dir, float phase);

/* Draw the HD sprites over an already-scaled frame. `native_w`/`native_h` are
 * the dimensions the PPU drew (the sheet coordinates are native pixels) and
 * `margin_left` is how many native columns precede the authentic 256.
 * Returns how many actors were drawn. */
int  issd_hdsprite_composite(const Ppu *ppu,
                             const uint32_t *native, int native_w, int native_h,
                             uint32_t *hi, int scale, int margin_left);

/* Diagnostics for the log and for tests. */
int  issd_hdsprite_last_drawn(void);
void issd_hdsprite_last_bbox(int out[4]);
void issd_hdsprite_last_colours(uint32_t out[6]);

#ifdef __cplusplus
}
#endif

#endif /* ISSD_HDSPRITE_H */
