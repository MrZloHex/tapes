/* The small moving microcassette on the Record view, drawn per style after the
 * mockup, and the reel physics behind it. Tape runs from the supply reel
 * (right) to the take-up reel (left); a reel turns at tape speed / pack radius.
 * Hub radius 5 mm; a full pack is 12.2 mm on a 90-minute cassette (45 minutes a
 * side at 2.4 cm/s). A shorter cassette has less tape, so its pack area is
 * proportionally smaller. */
#ifndef UI_CASSETTE_H
#define UI_CASSETTE_H

#include "ui.h"

#define CASS_HUB_MM 5.0
#define CASS_FULL_MM 12.2
#define CASS_FULL_SIDE_MIN 45     /* a side of an MC-90 fills the reel window */

typedef struct {
    double r_left, r_right;       /* pack radii, mm */
    double a_left, a_right;       /* reel angles, degrees clockwise */
    double a_pinch;               /* pinch roller angle, degrees clockwise */
    double flow;                  /* tape flow marks offset, 0.1 mm (0..40) */
} cass_pose;

/* Seconds in one side of side_minutes at 2.4 cm/s (lib_cassette_minutes: MC-30
 * 15, MC-60 30, MC-90 45; 0 counts as 30); 1.2 cm/s doubles. */
double cass_side_seconds(int side_minutes, double speed_cms);
/* Where everything is t seconds into a side of `total` seconds at speed_cms:
 * pack radii grow and shrink by area (r^2 linear in t, with the full pack's area
 * scaled by side_minutes / 45, so the speed changes the time but not the amount
 * of tape), and the angles are the exact integrals of speed / radius over time,
 * so any t gives the same picture. */
void cass_pose_at(double t, double total, double speed_cms, int side_minutes, cass_pose *p);

/* Draws the cassette in w x h (aspect 516:362); rec marks the head and moves
 * the flow marks. */
void ui_cassette(ui *u, float x, float y, float w, float h, const cass_pose *p, int rec);
/* Writes text on the label of the cassette ui_cassette drew in the same box. */
void ui_cassette_label(ui *u, float x, float y, float w, float h, const char *text);

#endif
