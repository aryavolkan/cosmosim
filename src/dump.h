#ifndef DUMP_H
#define DUMP_H

#include "body.h"

/* Per-frame body dumps for cosmoviz (`cosmosim --dump dir`, format "cosmosim-dump/1").
   Frame file: "CSD1" u32 version(1) u32 n f64 time, then n 64-byte little-endian records
   f32 x y z vx vy vz mass; u32 type; f32 sx sy sz mdot lum rho u; u32 id.
   Dead bodies (mass <= 0) are not written. cosmosim.json indexes the frames. */

int dump_begin(const char *dir, double dt);                          /* 0 on success */
int dump_frame(const Body *bodies, int n, int frame, double time);   /* bodies written, or -1 */
void dump_end(void);

#endif
