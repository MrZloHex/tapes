/* Proportional layout with draggable borders, shared by the views. No SDL here:
 * everything below is plain arithmetic on logical pixels, so it can be tested
 * without a window (the drawing, cursor and mouse glue is in splitter.h).
 *
 * A view's layout is a small tree of splits. A split lays a row or a column of
 * items (panels, or the room of a further split) into a rectangle: the view
 * describes the items in a lay_spec and resolves it with lay_resolve; an item
 * that holds another split is resolved again into the rectangle it got.
 *
 * Each item has
 *   weight  its default share of the free space (any unit: only the ratios count);
 *   min     the least it needs, in logical pixels, which is always honoured;
 *   max     the most it can use (0: no limit);
 *   fixed   > 0: exactly this size, taking no part in the sharing (a player bar,
 *           a toolbar strip), and no border to drag next to it;
 *   hidden  not there at the moment: no size and no gap, but its weight is kept
 *           so it comes back as it was.
 * The space left after the gaps and the fixed items is shared by weight. An item
 * that would get less than its min is held at its min and the others share the
 * rest again; the same for a max. If the minimums alone do not fit (a very small
 * window), every flexible item gets its min scaled down by the same factor, so
 * all of them still show, in the proportions of their minimums; fixed items keep
 * their size, and if they alone do not fit they overflow and the flexible ones
 * get nothing. If every item is held at its max, the rest of the room stays empty
 * at the end.
 *
 * Between two neighbouring items that are both flexible there is a splitter: a
 * band of LAY_BAND pixels over the gap (the gap itself is only what the view
 * wants to show). Dragging it moves the border; only the two neighbours change,
 * each held to its min and max. The result is kept as the weights of the split
 * (lay_state), which are proportions: they carry over to any window size. A
 * double click on a splitter forgets the weights of its split (the defaults come
 * back). The weights of a view are saved in the settings file as one line
 * (lay_state_format, lay_state_parse).
 *
 * Tabs. A split with tabs = 1 turns into a tab group when its visible items'
 * minimums (and fixed sizes and gaps) do not fit along its direction: a strip of
 * LAY_TAB_H pixels across the top of its rectangle holds one tab per visible item
 * (the spec's label), and only the selected item is there, in the rest of the
 * rectangle; the others get an empty rectangle (w = h = 0) and must not draw. It
 * has no splitters then. To go back to the panels the room must exceed what the
 * minimums need by LAY_HYST, so a window being resized does not flicker between the
 * two. Which tab is selected is kept in the lay_state per split (a view's tabs are
 * saved in the settings: lay_tabs_format, lay_tabs_parse); a tab never chosen is the
 * spec's tab_def. The tab strips are drawn and clicked by splitter.h. A view whose key
 * reaches a panel hidden behind a tab calls lay_show to bring it up. */
#ifndef UI_LAYOUT_H
#define UI_LAYOUT_H

#include <stddef.h>

#define LAY_SLOTS 6             /* items in one split, at most */
#define LAY_SPLITS 8            /* splits of one view, at most */
#define LAY_FRAME_MAX 16        /* splits resolved in one frame, at most */
#define LAY_BAND 6              /* thickness of a splitter's hit band */
#define LAY_TAB_H 28            /* the tab strip of a tab group */
#define LAY_TAB_GAP 6           /* and the room between it and the item */
#define LAY_HYST 24             /* how much more room than the minimums to leave the tabs */

enum { LAY_ROW, LAY_COL };      /* items side by side, or one above the other */

typedef struct {
    float weight, min, max, fixed;
    int hidden;
} lay_item;

typedef struct {
    int dir;                    /* LAY_ROW or LAY_COL */
    float gap;                  /* between neighbouring visible items */
    int n;                      /* items, at most LAY_SLOTS: item i is the split's slot i */
    lay_item item[LAY_SLOTS];
    int tabs;                   /* 1: turns into tabs when the minimums do not fit */
    int tab_def;                /* the tab shown until one is chosen */
    const char *label[LAY_SLOTS];   /* the tabs' names, by item */
    float tab_w[LAY_SLOTS];     /* the tabs' widths, by item (all 0: the strip shared alike) */
    float tab_room;             /* room the view keeps at the right end of the strip, for its own keys
                                 * (the view paints that part of the strip, before the tabs are drawn) */
    int tab_attached;           /* the item starts right under the strip (it has no title of its own) */
} lay_spec;

typedef struct { float x, y, w, h; } lay_rect;

/* A view's saved weights: one group per split, one weight per item (the slot of
 * the item in its spec). A group of zeros means "the defaults". */
typedef struct {
    float w[LAY_SPLITS][LAY_SLOTS];
    int tab[LAY_SPLITS];                /* the tab chosen, plus 1 (0: none yet); saved */
    unsigned char tabbed[LAY_SPLITS];   /* the split was a tab group when last resolved; not saved */
} lay_state;

/* The views that keep a layout; the order of the settings' layout array. */
enum { LAY_LIBRARY, LAY_REVIEW, LAY_RECORD, LAY_DOCK, LAY_VIEWS };

/* ---- solving ---- */

/* The weights a split really uses: those in group (NULL: none) when every flexible
 * item of spec has a positive one, else the spec's defaults. */
void lay_weights(const lay_spec *sp, const float *group, float *out);
/* The sizes along the split's axis, for length pixels: size[i] for each item,
 * 0 for hidden ones. group: the saved weights of the split or NULL. */
void lay_solve(const lay_spec *sp, const float *group, float length, float *size);

/* ---- resolving and dragging ---- */

typedef struct {
    lay_state *st;              /* whose weights (NULL: the defaults, no splitters) */
    int id;                     /* which split of that view */
    lay_spec sp;
    float x, y, w, h;           /* the rectangle it was resolved in */
    float size[LAY_SLOTS];      /* along the axis */
    lay_rect rect[LAY_SLOTS];
    int tabbed;                 /* a tab group: only item sel has a rectangle */
    int sel;
    lay_rect strip;             /* the tab strip */
} lay_split;

/* What one frame resolved, and the drag in progress (which outlives the frames). */
typedef struct {
    lay_split sp[LAY_FRAME_MAX];
    int n;
    /* the splitter under the mouse, and the one being dragged: item a of split id of st */
    lay_state *hover_st, *drag_st;
    int hover_id, hover_a, drag_id, drag_a, drag_b;
    int hover, dragging;
    float drag_from;            /* the mouse along the axis when the drag began */
    lay_split drag_at;          /* the split as it was then */
    int changed;                /* weights changed since lay_take_changed */
} lay_frame;

/* Forgets the splits of the last frame (not the drag). Call at the start of a frame. */
void lay_frame_begin(lay_frame *f);
/* Resolves sp into the rectangle x, y, w, h: out[i] is the rectangle of item i
 * (empty for a hidden one). Remembers the split so its borders can be dragged
 * when st is not NULL; st->w[id] are its saved weights. */
void lay_resolve(lay_frame *f, lay_state *st, int id, const lay_spec *sp, float x, float y, float w, float h,
                 lay_rect *out);

/* ---- tabs ---- */

/* The item selected in a split's tab group (a visible one), from its saved choice. */
int lay_tab_sel(const lay_spec *sp, const lay_state *st, int id);
/* 1 if split id of st was a tab group when last resolved. */
int lay_tabbed(const lay_state *st, int id);
/* The tab of an item in the strip of a tabbed split; 0 if it is not one or hidden. */
int lay_tab_rect(const lay_split *s, int item, lay_rect *out);
/* Chooses the tab (saved with the settings: sets the changed flag). */
void lay_select(lay_frame *f, lay_state *st, int id, int item);
/* The same only while the split shows tabs; 1 if it did (the item is brought to the front
 * or already was), 0 if there are no tabs (the item is on screen anyway). */
int lay_show(lay_frame *f, lay_state *st, int id, int item);
/* Mouse press on a tab strip: 1 if it was on a tab (which is chosen). */
int lay_tab_press(lay_frame *f, float x, float y);

/* The band of the splitter after item a (to the next visible item); 0 if there is none. */
int lay_band(const lay_split *s, int a, lay_rect *out);
/* The splitter at a point: its split in this frame (index) and the item before it; 0 if none. */
int lay_hit(const lay_frame *f, float x, float y, int *split, int *a);

/* Mouse, in logical pixels. press: a button went down (clicks: 2 = a double click);
 * returns 1 if it was on a splitter (a drag starts, or on a double click the split's
 * weights are forgotten). move: the mouse moved; returns 1 while dragging. release:
 * ends the drag; returns 1 if there was one. */
int lay_press(lay_frame *f, float x, float y, int clicks);
int lay_move(lay_frame *f, float x, float y);
int lay_release(lay_frame *f);
/* 1 once after weights changed (to save them). */
int lay_take_changed(lay_frame *f);
/* The splitter to show as active (dragged, else hovered): its split in this frame and
 * its item a; 0 if none. */
int lay_active(const lay_frame *f, int *split, int *a);
/* Sets the hover from the mouse (mouse_in 0: none). Not while dragging. */
void lay_hover_at(lay_frame *f, int mouse_in, float x, float y);
/* Gives the weights of one split, or of the whole of a view, back to the defaults. */
void lay_reset_split(lay_state *st, int id);
void lay_state_reset(lay_state *st);

/* ---- the settings file ---- */

/* The tabs chosen, one number per split (-1: none yet); "tabs_library". Empty (0) when
 * none was chosen. Parsing refuses garbled text whole. */
const char *lay_tabs_key(int view);
int lay_tabs_format(const lay_state *st, int view, char *out, size_t cap);
int lay_tabs_parse(lay_state *st, int view, const char *text);

/* The settings key of a view ("layout_library"), and the text of its weights: groups
 * separated by ';', weights by ','. Empty (return 0) when nothing is changed from the
 * defaults. */
const char *lay_view_key(int view);
int lay_state_format(const lay_state *st, int view, char *out, size_t cap);
/* Takes the text back. Anything that does not fit the view (garbled, the wrong number
 * of splits or items, a weight that is not a sane number) is refused whole: 0, and st
 * stays as it was. */
int lay_state_parse(lay_state *st, int view, const char *text);

#endif
