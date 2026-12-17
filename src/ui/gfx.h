/* Antialiased shapes on SDL_Renderer, in device pixels: convex fills with a soft
 * edge (a one pixel fringe, or a wide one for shadows), strokes, arcs, rings and
 * solid, linear or radial paints. Everything goes through SDL_RenderGeometry, so
 * the software renderer (headless tests and screenshots) draws the same picture. */
#ifndef UI_GFX_H
#define UI_GFX_H

#include <stdint.h>
#include <SDL3/SDL.h>

enum { GP_SOLID, GP_LINEAR, GP_RADIAL };

typedef struct {
    int kind;
    float x0, y0, x1, y1;   /* linear: from (x0,y0) to (x1,y1); radial: centre (x0,y0), radius x1 */
    int n;                  /* stops (1..4) */
    float off[4];
    SDL_FColor c[4];
} gpaint;

typedef struct { float x, y; } gpt;

SDL_FColor g_col(uint32_t rgb, float a);
gpaint gp_solid(uint32_t rgb, float a);
gpaint gp_vert(float y0, uint32_t c0, float a0, float y1, uint32_t c1, float a1);
gpaint gp_radial(float cx, float cy, float r, int n, const float *off, const uint32_t *c, float a);
SDL_FColor gp_eval(const gpaint *p, float x, float y);

/* Rounded rectangle path, clockwise, corners of radius r (0: square). Returns the
 * number of points (at most 4 * (GFX_ARC_MAX + 1)). */
#define GFX_ARC_MAX 24
int g_rrect_path(float x, float y, float w, float h, float r, gpt *out);
/* Points along an arc (angles in radians, clockwise from +x on screen). */
int g_arc_path(float cx, float cy, float r, float a0, float a1, gpt *out, int max);

/* Convex fill: feather 0 draws hard edges (pixel-aligned rectangles), 1 antialiases,
 * larger values make a soft edge centred on the path (shadows and glows). */
void g_fill_path(SDL_Renderer *r, const gpt *p, int n, const gpaint *paint, float feather);
/* Fan from p[0] (star-shaped regions), hard edges. */
void g_fill_fan(SDL_Renderer *r, const gpt *p, int n, const gpaint *paint);
void g_fill_rrect(SDL_Renderer *r, float x, float y, float w, float h, float rad, const gpaint *paint);
void g_fill_circle(SDL_Renderer *r, float cx, float cy, float rad, const gpaint *paint);
/* Outer soft shadow of a rounded rectangle. */
void g_shadow(SDL_Renderer *r, float x, float y, float w, float h, float rad, float blur,
              uint32_t rgb, float a);
/* Inner shadow: darker towards the edges, offset downwards by dy (clip to the box first). */
void g_inset(SDL_Renderer *r, float x, float y, float w, float h, float rad, float dy, float blur,
             uint32_t rgb, float a);
/* Polyline stroke of width w; closed joins the ends; round adds round caps. */
void g_stroke(SDL_Renderer *r, const gpt *p, int n, int closed, float w, const gpaint *paint, int round);
/* Dashed stroke along a polyline: dash, gap lengths in pixels, starting at offset. */
void g_dash(SDL_Renderer *r, const gpt *p, int n, int closed, float w, const gpaint *paint,
            float dash, float gap, float offset, int round);
void g_line(SDL_Renderer *r, float x0, float y0, float x1, float y1, float w, const gpaint *paint, int round);

#endif
