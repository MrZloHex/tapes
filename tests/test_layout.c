/* The shared layout (src/ui/layout.c, no SDL): sharing by weight, minimums (also at the
 * smallest window), maximums, fixed and hidden items, dragging a border (clamping, the
 * others staying where they are), the double click, and the weights as text. */
#include <math.h>
#include <string.h>

#include "layout.h"
#include "testutil.h"

static float sum(const float *v, int n)
{
    float t = 0;
    for (int i = 0; i < n; i++) t += v[i];
    return t;
}

/* Library's row as the view declares it. */
static lay_spec library_row(void)
{
    lay_spec s = { LAY_ROW, 8, 3, { { .weight = 240, .min = 220 }, { .weight = 784, .min = 460 },
                                    { .weight = 320, .min = 290 } } };
    return s;
}

static void test_proportions(void)
{
    lay_spec s = { LAY_ROW, 8, 2, { { .weight = 1, .min = 10 }, { .weight = 3, .min = 10 } } };
    float z[LAY_SLOTS];
    lay_solve(&s, NULL, 408, z);
    CHECK_NEAR(z[0], 100, 1e-3);
    CHECK_NEAR(z[1], 300, 1e-3);
    /* the same weights at another size: the same proportions */
    lay_solve(&s, NULL, 808, z);
    CHECK_NEAR(z[0], 200, 1e-3);
    CHECK_NEAR(z[1], 600, 1e-3);

    /* Library's defaults: today's widths at 1440 (the view is 1360 wide), growing at larger windows */
    s = library_row();
    lay_solve(&s, NULL, 1360, z);
    CHECK_NEAR(z[0], 240, 1);
    CHECK_NEAR(z[1], 784, 1);
    CHECK_NEAR(z[2], 320, 1);
    lay_solve(&s, NULL, 2480, z);
    CHECK(z[0] > 400 && z[2] > 500 && z[1] > 1300);
    CHECK_NEAR(sum(z, 3), 2480 - 16, 1e-2);
}

static void test_fixed_hidden(void)
{
    lay_spec s = { LAY_COL, 8, 3, { { .weight = 409, .min = 206 }, { .weight = 340, .min = 340 }, { .fixed = 46 } } };
    float z[LAY_SLOTS];
    lay_solve(&s, NULL, 811, z);
    CHECK_NEAR(z[2], 46, 1e-4);
    CHECK_NEAR(z[0] + z[1], 811 - 46 - 16, 1e-2);
    CHECK_NEAR(z[0], 409, 1);
    CHECK_NEAR(z[1], 340, 1);

    /* hidden: no size and no gap, and the others share its room */
    s.item[1].hidden = 1;
    lay_solve(&s, NULL, 811, z);
    CHECK(z[1] == 0);
    CHECK_NEAR(z[0], 811 - 46 - 8, 1e-2);
    lay_frame f;
    memset(&f, 0, sizeof f);
    lay_state st;
    lay_state_reset(&st);
    lay_rect r[3];
    lay_resolve(&f, &st, 0, &s, 10, 20, 100, 811, r);
    CHECK_NEAR(r[0].y, 20, 1e-4);
    CHECK_NEAR(r[2].y, 20 + z[0] + 8, 1e-3);
    CHECK(r[1].h == 0 && r[2].w == 100);
    /* a border next to a fixed or a hidden item cannot be dragged */
    lay_rect b;
    CHECK(!lay_band(&f.sp[0], 0, &b));
    CHECK(!lay_band(&f.sp[0], 1, &b));
}

static void test_minimums(void)
{
    /* the smallest window: 1100 x 700, the view 1022 wide (the level meter's strip takes the rest) and
     * 611 high; every minimum is honoured and everything fits */
    lay_spec s = library_row();
    float z[LAY_SLOTS];
    lay_solve(&s, NULL, 1022, z);
    CHECK(z[0] >= 220 - 1e-3 && z[1] >= 460 - 1e-3 && z[2] >= 290 - 1e-3);
    CHECK_NEAR(sum(z, 3), 1022 - 16, 1e-2);
    CHECK_NEAR(z[0], 220, 1e-3);                    /* held at its minimum, not squeezed below it */
    CHECK_NEAR(z[2], 290, 1e-3);

    lay_spec col = { LAY_COL, 8, 3, { { .weight = 409, .min = 206 }, { .weight = 340, .min = 340 }, { .fixed = 46 } } };
    lay_solve(&col, NULL, 611, z);
    CHECK_NEAR(z[1], 340, 1e-3);
    CHECK_NEAR(z[0], 611 - 46 - 16 - 340, 1e-2);
    CHECK(z[0] >= 206);

    /* minimums that do not fit: all shrink by the same factor, fixed ones stay */
    lay_solve(&col, NULL, 400, z);
    CHECK_NEAR(z[2], 46, 1e-4);
    CHECK_NEAR(z[0] + z[1], 400 - 46 - 16, 1e-2);
    CHECK_NEAR(z[0] / z[1], 206.0 / 340.0, 1e-3);
    /* fixed items alone overflow: the flexible ones get nothing */
    lay_solve(&col, NULL, 40, z);
    CHECK(z[0] == 0 && z[1] == 0 && z[2] == 46);
}

static void test_max_and_saved(void)
{
    /* a maximum: the rest goes to the others */
    lay_spec s = { LAY_ROW, 0, 3, { { .weight = 1, .min = 10 }, { .weight = 1, .min = 10, .max = 50 },
                                   { .weight = 1, .min = 10 } } };
    float z[LAY_SLOTS];
    lay_solve(&s, NULL, 300, z);
    CHECK_NEAR(z[1], 50, 1e-3);
    CHECK_NEAR(z[0], 125, 1e-3);
    CHECK_NEAR(z[2], 125, 1e-3);
    /* all held at their maximum: the room left stays empty */
    s.item[0].max = 20;
    s.item[2].max = 20;
    lay_solve(&s, 300 > 0 ? NULL : NULL, 300, z);
    CHECK_NEAR(sum(z, 3), 90, 1e-3);

    /* saved weights are used; one missing (a zero) or not a number: the defaults */
    lay_spec t = { LAY_ROW, 0, 2, { { .weight = 1, .min = 10 }, { .weight = 1, .min = 10 } } };
    float g[LAY_SLOTS] = { 3, 1 };
    lay_solve(&t, g, 400, z);
    CHECK_NEAR(z[0], 300, 1e-3);
    g[1] = 0;
    lay_solve(&t, g, 400, z);
    CHECK_NEAR(z[0], 200, 1e-3);
    g[0] = NAN;
    g[1] = 1;
    lay_solve(&t, g, 400, z);
    CHECK_NEAR(z[0], 200, 1e-3);
}

/* the splitter between item a and the next: its middle */
static void band_mid(const lay_frame *f, int sp, int a, float *x, float *y)
{
    lay_rect b;
    CHECK(lay_band(&f->sp[sp], a, &b));
    *x = b.x + b.w / 2;
    *y = b.y + b.h / 2;
}

static void test_drag(void)
{
    lay_frame f;
    memset(&f, 0, sizeof f);
    lay_state st;
    lay_state_reset(&st);
    lay_spec s = library_row();
    lay_rect r[3];
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1360, 700, r);
    CHECK(f.n == 1);
    float x, y;
    band_mid(&f, 0, 0, &x, &y);
    CHECK_NEAR(x, r[0].x + r[0].w + 4, 1e-3);       /* in the middle of the 8 px gap */
    lay_rect b;
    CHECK(lay_band(&f.sp[0], 0, &b) && b.w == LAY_BAND && b.h == 700);
    int sp, a;
    CHECK(lay_hit(&f, x, y, &sp, &a) && sp == 0 && a == 0);
    CHECK(!lay_hit(&f, r[0].x + 10, y, &sp, &a));   /* inside a panel: no splitter */
    CHECK(lay_hit(&f, x + 2.9f, y, &sp, &a) && !lay_hit(&f, x + 3.1f, y, &sp, &a));

    /* drag the first border 100 px to the right: the browser grows, the middle shrinks, the inspector stays */
    float w2_0 = r[2].w, x2_0 = r[2].x;
    CHECK(lay_press(&f, x, y, 1) && f.dragging);
    CHECK(lay_move(&f, x + 100, y));
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1360, 700, r);
    CHECK_NEAR(r[0].w, 340, 0.01);
    CHECK_NEAR(r[1].w, 684, 0.01);
    CHECK_NEAR(r[2].w, w2_0, 0.01);
    CHECK_NEAR(r[2].x, x2_0, 0.01);
    CHECK(lay_release(&f));
    CHECK(lay_take_changed(&f) && !lay_take_changed(&f));
    /* the same proportions in a wider window */
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 2480, 700, r);
    CHECK_NEAR(r[0].w / r[1].w, 340.0 / 684.0, 0.01);

    /* clamped by the minimums: all the way left stops at the browser's 220, all the way right at
     * the middle's 460 */
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1360, 700, r);
    band_mid(&f, 0, 0, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x - 1000, y);
    lay_release(&f);
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1360, 700, r);
    CHECK_NEAR(r[0].w, 220, 0.01);
    CHECK_NEAR(r[2].w, w2_0, 0.01);
    band_mid(&f, 0, 0, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x + 1000, y);
    lay_release(&f);
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1360, 700, r);
    CHECK_NEAR(r[1].w, 460, 0.01);
    CHECK_NEAR(r[2].w, w2_0, 0.01);
    CHECK_NEAR(r[0].w + r[1].w + r[2].w, 1360 - 16, 0.01);

    /* the second border, in the small window where the browser and inspector sit at their minimums: the
     * others do not move while the middle and the inspector trade */
    lay_state_reset(&st);
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1022, 600, r);
    CHECK_NEAR(r[0].w, 220, 1e-3);
    float w0 = r[0].w, w1 = r[1].w;
    band_mid(&f, 0, 1, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x - 20, y);
    lay_release(&f);
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 8, 57, 1022, 600, r);
    CHECK_NEAR(r[0].w, w0, 0.01);
    CHECK_NEAR(r[1].w, w1 - 20, 0.01);
    CHECK_NEAR(r[2].w, 290 + 20, 0.01);

    /* a column: the vertical border moves with y */
    lay_spec col = { LAY_COL, 8, 3, { { .weight = 409, .min = 206 }, { .weight = 340, .min = 340 }, { .fixed = 46 } } };
    lay_state st2;
    lay_state_reset(&st2);
    lay_frame_begin(&f);
    lay_resolve(&f, &st2, 0, &col, 8, 57, 1360, 811, r);
    band_mid(&f, 0, 0, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x + 500, y - 50);                    /* sideways does nothing here */
    lay_release(&f);
    lay_frame_begin(&f);
    lay_resolve(&f, &st2, 0, &col, 8, 57, 1360, 811, r);
    CHECK_NEAR(r[0].h, 409 - 50, 1.01);
    CHECK_NEAR(r[1].h + r[0].h + 16 + 46, 811, 0.01);
    CHECK_NEAR(r[2].h, 46, 1e-3);

    /* a hidden item keeps its weight, so it comes back as it was */
    lay_spec three = { LAY_COL, 0, 3, { { .fixed = 40 }, { .weight = 55, .min = 50 }, { .weight = 45, .min = 50, .hidden = 1 } } };
    lay_state st3;
    lay_state_reset(&st3);
    memset(&f, 0, sizeof f);
    lay_resolve(&f, &st3, 1, &three, 0, 0, 100, 300, r);
    CHECK(!lay_hit(&f, 50, 100, &sp, &a));            /* alone: nothing to drag */
    three.item[2].hidden = 0;
    lay_frame_begin(&f);
    lay_resolve(&f, &st3, 1, &three, 0, 0, 100, 300, r);
    band_mid(&f, 0, 1, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x, y + 30);
    lay_release(&f);
    three.item[2].hidden = 1;
    lay_frame_begin(&f);
    lay_resolve(&f, &st3, 1, &three, 0, 0, 100, 300, r);
    CHECK_NEAR(r[1].h, 260, 1e-3);                    /* hidden again: the other takes all */
    three.item[2].hidden = 0;
    lay_frame_begin(&f);
    lay_resolve(&f, &st3, 1, &three, 0, 0, 100, 300, r);
    CHECK_NEAR(r[1].h, 260 * 0.55 + 30, 1e-2);          /* shown again: as it was dragged */
    CHECK_NEAR(r[1].h + r[2].h, 260, 1e-3);
}

static void test_reset(void)
{
    lay_frame f;
    memset(&f, 0, sizeof f);
    lay_state st;
    lay_state_reset(&st);
    lay_spec s = library_row(), col = { LAY_COL, 8, 3, { { .fixed = 100 }, { .weight = 1, .min = 10 }, { .weight = 1, .min = 10 } } };
    lay_rect r[3];
    lay_resolve(&f, &st, 0, &s, 0, 0, 1360, 700, r);
    lay_resolve(&f, &st, 1, &col, 0, 0, 400, 700, r);
    float x, y;
    band_mid(&f, 0, 0, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x + 60, y);
    lay_release(&f);
    band_mid(&f, 1, 1, &x, &y);
    lay_press(&f, x, y, 1);
    lay_move(&f, x, y + 60);
    lay_release(&f);
    lay_take_changed(&f);
    CHECK(st.w[0][0] > 0 && st.w[1][1] > 0);
    /* a double click on a border: that split goes back to its defaults, the other keeps its sizes */
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 0, 0, 1360, 700, r);
    lay_resolve(&f, &st, 1, &col, 0, 0, 400, 700, r);
    band_mid(&f, 0, 0, &x, &y);
    CHECK(lay_press(&f, x, y, 2));
    CHECK(!f.dragging && lay_take_changed(&f));
    CHECK(st.w[0][0] == 0 && st.w[0][1] == 0 && st.w[0][2] == 0);
    CHECK(st.w[1][1] > 0);
    lay_frame_begin(&f);
    lay_resolve(&f, &st, 0, &s, 0, 0, 1360, 700, r);
    CHECK_NEAR(r[0].w, 240, 1);
    /* a press elsewhere is not ours */
    CHECK(!lay_press(&f, r[0].x + 5, 300, 1) && !f.dragging);
    lay_state_reset(&st);
    CHECK(st.w[1][1] == 0);
}

static void test_text(void)
{
    lay_state st, back;
    lay_state_reset(&st);
    char t[256];
    CHECK(lay_state_format(&st, LAY_LIBRARY, t, sizeof t) == 0 && !t[0]);   /* nothing changed: nothing written */
    CHECK(!strcmp(lay_view_key(LAY_LIBRARY), "layout_library") && !strcmp(lay_view_key(LAY_REVIEW), "layout_review") &&
          !strcmp(lay_view_key(LAY_RECORD), "layout_record"));
    {   /* Record: three splits of three */
        lay_state rs;
        CHECK(lay_state_parse(&rs, LAY_RECORD, "1,2,3;1,1,2;0") && !lay_state_parse(&rs, LAY_RECORD, "1,2,3;1,1,2"));
    }

    st.w[0][0] = 340; st.w[0][1] = 684; st.w[0][2] = 320;
    CHECK(lay_state_format(&st, LAY_LIBRARY, t, sizeof t) > 0);
    CHECK(strchr(t, ';') && !strchr(t, ' '));
    lay_state_reset(&back);
    CHECK(lay_state_parse(&back, LAY_LIBRARY, t));
    float tot = 340 + 684 + 320;
    CHECK_NEAR(back.w[0][0], 340 / tot, 1e-4);
    CHECK_NEAR(back.w[0][1], 684 / tot, 1e-4);
    CHECK_NEAR(back.w[0][2], 320 / tot, 1e-4);
    CHECK(back.w[1][0] == 0 && back.w[1][1] == 0);                         /* the unset split stays unset */
    /* the second split set as well (a fixed item's slot is 0) */
    st.w[1][0] = 0; st.w[1][1] = 1; st.w[1][2] = 3;
    CHECK(lay_state_format(&st, LAY_REVIEW, t, sizeof t) > 0);
    CHECK(lay_state_parse(&back, LAY_REVIEW, t));
    CHECK_NEAR(back.w[1][2], 0.75, 1e-4);
    CHECK(back.w[1][0] == 0);

    /* garbage and mismatches are refused whole and change nothing */
    static const char *const bad[] = {
        "", "abc", "1,2,3", "1,2,3;", "1,2;1,2,3", "1,2,3;1,2", "1,2,3;1,2,3;1,2,3", "1,2,3;1,x,3", "1,2,3;1,2,3 junk",
        "-1,2,3;1,2,3", "nan,2,3;1,2,3", "inf,2,3;1,2,3", "1,,3;1,2,3", "1,2,3,4;1,2,3", "1e9,2,3;1,2,3",
        "1,2,3;1,2,3,4,5,6,7,8", ",;,", ";",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        lay_state keep = back;
        CHECK(!lay_state_parse(&back, LAY_LIBRARY, bad[i]));
        CHECK(!memcmp(&keep, &back, sizeof back));
    }
    CHECK(!lay_state_parse(&back, LAY_VIEWS, "1,2,3;1,2,3") && !lay_state_parse(&back, LAY_LIBRARY, NULL));
    CHECK(lay_state_parse(&back, LAY_LIBRARY, "0;0") && back.w[0][0] == 0 && back.w[1][2] == 0);
    CHECK(lay_state_parse(&back, LAY_LIBRARY, "1,2,3;0"));
    /* too small a buffer: nothing, not half a line */
    CHECK(lay_state_format(&st, LAY_LIBRARY, t, 6) == 0 && !t[0]);
}

int main(void)
{
    test_proportions();
    test_fixed_hidden();
    test_minimums();
    test_max_and_saved();
    test_drag();
    test_reset();
    test_text();
    TEST_DONE();
}
