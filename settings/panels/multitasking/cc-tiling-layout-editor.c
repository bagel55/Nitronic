/*
 * A tiling layout, drawn as a small screen; editable:
 * click a tile to split it in two (side by side, or one above the other in
 * stacked mode; Shift does the other), drag the line between tiles to resize
 * them, right-click a tile to remove it (the tiles next to it grow to fill
 * its place). Each tile shows its share of the screen; changes can be
 * undone and redone.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <math.h>

#include "cc-tiling-layout-editor.h"

#define ASPECT (16.0 / 9.0)
#define EPS 0.0004
#define MIN_SIZE 0.05
#define SPLIT_GRID 0.05   /* a click cuts on 5% steps */
#define DRAG_GRID 0.001   /* dragging a line is fine-grained */
#define EDGE_GRAB 6.0

typedef enum {
    LINE_NONE,
    LINE_VERTICAL,   /* a vertical line: moves along x */
    LINE_HORIZONTAL,
} LineKind;

struct _CcTilingLayoutEditor {
    GtkWidget parent_instance;

    GArray *tiles;
    gboolean editable;

    double pointer_x, pointer_y;
    gboolean pointer_inside;
    gboolean shift;
    gboolean stacked;

    /* Undo history: copies of the tiles */
    GPtrArray *undo;
    GPtrArray *redo;

    /* Dragging a line */
    LineKind drag_kind;
    double drag_pos;             /* where the line was */
    double drag_min, drag_max;   /* the stretch of line being dragged */
    GArray *drag_before;         /* tiles before the drag */
};

enum {
    CHANGED,
    N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (CcTilingLayoutEditor, cc_tiling_layout_editor, GTK_TYPE_WIDGET)

static gboolean
near (double a, double b)
{
    return fabs (a - b) < EPS;
}

static double
snap (double v, double grid)
{
    return round (v / grid) * grid;
}

/* The screen inside the widget */
static graphene_rect_t
screen_rect (CcTilingLayoutEditor *self)
{
    double w = gtk_widget_get_width (GTK_WIDGET (self));
    double h = gtk_widget_get_height (GTK_WIDGET (self));
    double sw = MIN (w, h * ASPECT);
    double sh = sw / ASPECT;

    return GRAPHENE_RECT_INIT ((w - sw) / 2, (h - sh) / 2, sw, sh);
}

static void
to_layout (CcTilingLayoutEditor *self, double wx, double wy, double *lx, double *ly)
{
    graphene_rect_t s = screen_rect (self);

    *lx = CLAMP ((wx - s.origin.x) / s.size.width, 0, 1);
    *ly = CLAMP ((wy - s.origin.y) / s.size.height, 0, 1);
}

static int
tile_at (CcTilingLayoutEditor *self, double lx, double ly)
{
    for (guint i = 0; i < self->tiles->len; i++) {
        CcTile *t = &g_array_index (self->tiles, CcTile, i);

        if (lx >= t->x && lx <= t->x + t->width && ly >= t->y && ly <= t->y + t->height)
            return i;
    }
    return -1;
}

/* The line between tiles near the pointer: its position and, extended
 * through every tile that shares it, the stretch that moves together. */
static LineKind
line_at (CcTilingLayoutEditor *self, double wx, double wy, double *pos, double *from, double *to)
{
    graphene_rect_t s = screen_rect (self);
    double lx, ly;
    double gx = EDGE_GRAB / s.size.width, gy = EDGE_GRAB / s.size.height;

    to_layout (self, wx, wy, &lx, &ly);

    for (guint i = 0; i < self->tiles->len; i++) {
        CcTile *t = &g_array_index (self->tiles, CcTile, i);
        double right = t->x + t->width, bottom = t->y + t->height;
        gboolean in_y = ly >= t->y && ly <= bottom;
        gboolean in_x = lx >= t->x && lx <= right;
        LineKind kind = LINE_NONE;
        double p = 0, a = 0, b = 0;

        if (in_y && fabs (lx - right) < gx && right < 1 - EPS) {
            kind = LINE_VERTICAL; p = right; a = t->y; b = bottom;
        } else if (in_x && fabs (ly - bottom) < gy && bottom < 1 - EPS) {
            kind = LINE_HORIZONTAL; p = bottom; a = t->x; b = right;
        }

        if (kind == LINE_NONE)
            continue;

        /* Grow the stretch over tiles touching the line until stable */
        for (gboolean grew = TRUE; grew;) {
            grew = FALSE;
            for (guint j = 0; j < self->tiles->len; j++) {
                CcTile *o = &g_array_index (self->tiles, CcTile, j);
                double o1 = kind == LINE_VERTICAL ? o->y : o->x;
                double o2 = kind == LINE_VERTICAL ? o->y + o->height : o->x + o->width;
                double lo = kind == LINE_VERTICAL ? o->x : o->y;
                double hi = kind == LINE_VERTICAL ? o->x + o->width : o->y + o->height;

                if (!(near (lo, p) || near (hi, p)))
                    continue;
                if (o1 < b - EPS && o2 > a + EPS && (o1 < a - EPS || o2 > b + EPS)) {
                    a = MIN (a, o1);
                    b = MAX (b, o2);
                    grew = TRUE;
                }
            }
        }

        *pos = p; *from = a; *to = b;
        return kind;
    }

    return LINE_NONE;
}

static void
changed (CcTilingLayoutEditor *self)
{
    gtk_widget_queue_draw (GTK_WIDGET (self));
    g_signal_emit (self, signals[CHANGED], 0);
}

static void
push_undo (CcTilingLayoutEditor *self, GArray *state)
{
    g_ptr_array_add (self->undo, g_array_copy (state));
    g_ptr_array_set_size (self->redo, 0);
}

static gboolean
same_tiles (GArray *a, GArray *b)
{
    if (a->len != b->len)
        return FALSE;
    for (guint i = 0; i < a->len; i++) {
        CcTile *p = &g_array_index (a, CcTile, i), *q = &g_array_index (b, CcTile, i);

        if (!near (p->x, q->x) || !near (p->y, q->y) || !near (p->width, q->width) || !near (p->height, q->height))
            return FALSE;
    }
    return TRUE;
}

/* Whether a click splits top and bottom */
static gboolean
splits_stacked (CcTilingLayoutEditor *self)
{
    return self->stacked != self->shift;
}

/* The two tiles splitting t at the pointer would make */
static gboolean
split_parts (CcTile t, double lx, double ly, gboolean stacked, CcTile *a, CcTile *b)
{
    *a = t;
    *b = t;

    if (stacked) {
        double at = snap (ly, SPLIT_GRID);

        if (at - t.y < MIN_SIZE - EPS || t.y + t.height - at < MIN_SIZE - EPS)
            return FALSE;
        a->height = at - t.y;
        b->y = at;
        b->height = t.y + t.height - at;
    } else {
        double at = snap (lx, SPLIT_GRID);

        if (at - t.x < MIN_SIZE - EPS || t.x + t.width - at < MIN_SIZE - EPS)
            return FALSE;
        a->width = at - t.x;
        b->x = at;
        b->width = t.x + t.width - at;
    }
    return TRUE;
}

static void
split_tile (CcTilingLayoutEditor *self, int index, double lx, double ly, gboolean stacked)
{
    CcTile a, b;

    if (!split_parts (g_array_index (self->tiles, CcTile, index), lx, ly, stacked, &a, &b))
        return;

    push_undo (self, self->tiles);
    g_array_index (self->tiles, CcTile, index) = a;
    g_array_insert_val (self->tiles, index + 1, b);
    changed (self);
}

/* Remove a tile; the tiles on one side whose edges line up with it grow
 * over its place. Tries left, right, above, below. */
static void
remove_tile (CcTilingLayoutEditor *self, int index)
{
    CcTile t = g_array_index (self->tiles, CcTile, index);

    if (self->tiles->len <= 1)
        return;

    for (int side = 0; side < 4; side++) {
        g_autoptr(GArray) members = g_array_new (FALSE, FALSE, sizeof (guint));
        double covered = 0;
        gboolean fits = TRUE;

        for (guint i = 0; i < self->tiles->len; i++) {
            CcTile *o = &g_array_index (self->tiles, CcTile, i);
            gboolean touches;

            if ((int) i == index)
                continue;

            switch (side) {
            case 0: touches = near (o->x + o->width, t.x); break;
            case 1: touches = near (o->x, t.x + t.width); break;
            case 2: touches = near (o->y + o->height, t.y); break;
            default: touches = near (o->y, t.y + t.height); break;
            }
            if (!touches)
                continue;

            if (side < 2) {
                if (o->y >= t.y + t.height - EPS || o->y + o->height <= t.y + EPS)
                    continue;
                if (o->y < t.y - EPS || o->y + o->height > t.y + t.height + EPS)
                    fits = FALSE;
                covered += o->height;
            } else {
                if (o->x >= t.x + t.width - EPS || o->x + o->width <= t.x + EPS)
                    continue;
                if (o->x < t.x - EPS || o->x + o->width > t.x + t.width + EPS)
                    fits = FALSE;
                covered += o->width;
            }
            g_array_append_val (members, i);
        }

        if (!fits || members->len == 0 || !near (covered, side < 2 ? t.height : t.width))
            continue;

        push_undo (self, self->tiles);
        for (guint m = 0; m < members->len; m++) {
            CcTile *o = &g_array_index (self->tiles, CcTile, g_array_index (members, guint, m));

            switch (side) {
            case 0: o->width += t.width; break;
            case 1: o->x = t.x; o->width += t.width; break;
            case 2: o->height += t.height; break;
            default: o->y = t.y; o->height += t.height; break;
            }
        }
        g_array_remove_index (self->tiles, index);
        changed (self);
        return;
    }
}

static void
on_pressed (GtkGestureClick *gesture, int n_press, double x, double y, CcTilingLayoutEditor *self)
{
    guint button = gtk_gesture_single_get_current_button (GTK_GESTURE_SINGLE (gesture));
    GdkModifierType mods = gtk_event_controller_get_current_event_state (GTK_EVENT_CONTROLLER (gesture));
    double lx, ly, pos, from, to;
    int index;

    if (!self->editable)
        return;
    gtk_root_set_focus (gtk_widget_get_root (GTK_WIDGET (self)), GTK_WIDGET (self));
    if (line_at (self, x, y, &pos, &from, &to) != LINE_NONE)
        return;

    to_layout (self, x, y, &lx, &ly);
    index = tile_at (self, lx, ly);
    if (index < 0)
        return;

    if (button == GDK_BUTTON_SECONDARY)
        remove_tile (self, index);
    else
        split_tile (self, index, lx, ly, self->stacked != ((mods & GDK_SHIFT_MASK) != 0));
}

static void
on_drag_begin (GtkGestureDrag *gesture, double x, double y, CcTilingLayoutEditor *self)
{
    self->drag_kind = self->editable
        ? line_at (self, x, y, &self->drag_pos, &self->drag_min, &self->drag_max)
        : LINE_NONE;

    if (self->drag_kind == LINE_NONE) {
        gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_DENIED);
        return;
    }

    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    g_clear_pointer (&self->drag_before, g_array_unref);
    self->drag_before = g_array_copy (self->tiles);
}

static void
on_drag_update (GtkGestureDrag *gesture, double dx, double dy, CcTilingLayoutEditor *self)
{
    graphene_rect_t s = screen_rect (self);
    double delta, lo = 0, hi = 1, p;

    if (self->drag_kind == LINE_NONE || !self->drag_before)
        return;

    delta = self->drag_kind == LINE_VERTICAL ? dx / s.size.width : dy / s.size.height;

    /* Every tile on the line keeps at least MIN_SIZE */
    for (guint i = 0; i < self->drag_before->len; i++) {
        CcTile *o = &g_array_index (self->drag_before, CcTile, i);
        double o1 = self->drag_kind == LINE_VERTICAL ? o->y : o->x;
        double o2 = self->drag_kind == LINE_VERTICAL ? o->y + o->height : o->x + o->width;
        double start = self->drag_kind == LINE_VERTICAL ? o->x : o->y;
        double end = self->drag_kind == LINE_VERTICAL ? o->x + o->width : o->y + o->height;

        if (o1 >= self->drag_max - EPS || o2 <= self->drag_min + EPS)
            continue;
        if (near (end, self->drag_pos))
            lo = MAX (lo, start + MIN_SIZE);
        if (near (start, self->drag_pos))
            hi = MIN (hi, end - MIN_SIZE);
    }

    p = CLAMP (snap (self->drag_pos + delta, DRAG_GRID), lo, hi);

    for (guint i = 0; i < self->drag_before->len; i++) {
        CcTile *o = &g_array_index (self->drag_before, CcTile, i);
        CcTile *t = &g_array_index (self->tiles, CcTile, i);
        double o1 = self->drag_kind == LINE_VERTICAL ? o->y : o->x;
        double o2 = self->drag_kind == LINE_VERTICAL ? o->y + o->height : o->x + o->width;

        *t = *o;
        if (o1 >= self->drag_max - EPS || o2 <= self->drag_min + EPS)
            continue;

        if (self->drag_kind == LINE_VERTICAL) {
            if (near (o->x + o->width, self->drag_pos))
                t->width = p - o->x;
            else if (near (o->x, self->drag_pos)) {
                t->width = o->x + o->width - p;
                t->x = p;
            }
        } else {
            if (near (o->y + o->height, self->drag_pos))
                t->height = p - o->y;
            else if (near (o->y, self->drag_pos)) {
                t->height = o->y + o->height - p;
                t->y = p;
            }
        }
    }

    changed (self);
}

static void
on_drag_end (GtkGestureDrag *gesture, double dx, double dy, CcTilingLayoutEditor *self)
{
    if (self->drag_kind != LINE_NONE && self->drag_before && !same_tiles (self->drag_before, self->tiles)) {
        push_undo (self, self->drag_before);
        changed (self);
    }
    self->drag_kind = LINE_NONE;
    g_clear_pointer (&self->drag_before, g_array_unref);
}

static void
update_cursor (CcTilingLayoutEditor *self)
{
    double pos, from, to;
    LineKind kind = self->editable && self->pointer_inside
        ? line_at (self, self->pointer_x, self->pointer_y, &pos, &from, &to)
        : LINE_NONE;

    gtk_widget_set_cursor_from_name (GTK_WIDGET (self),
                                     kind == LINE_VERTICAL ? "col-resize" :
                                     kind == LINE_HORIZONTAL ? "row-resize" :
                                     self->editable ? "pointer" : NULL);
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

static void
on_motion (GtkEventControllerMotion *motion, double x, double y, CcTilingLayoutEditor *self)
{
    self->pointer_x = x;
    self->pointer_y = y;
    self->pointer_inside = TRUE;
    self->shift = (gtk_event_controller_get_current_event_state (GTK_EVENT_CONTROLLER (motion)) & GDK_SHIFT_MASK) != 0;
    update_cursor (self);
}

static void
on_leave (GtkEventControllerMotion *motion, CcTilingLayoutEditor *self)
{
    self->pointer_inside = FALSE;
    update_cursor (self);
}

static gboolean
on_modifiers (GtkEventControllerKey *key, GdkModifierType state, CcTilingLayoutEditor *self)
{
    self->shift = (state & GDK_SHIFT_MASK) != 0;
    gtk_widget_queue_draw (GTK_WIDGET (self));
    return FALSE;
}

/* "50" or "33.3" */
static char *
percent (double fraction)
{
    double v = round (fraction * 1000) / 10;

    if (fabs (v - round (v)) < 0.05)
        return g_strdup_printf ("%d", (int) round (v));
    return g_strdup_printf ("%.1f", v);
}

/* "50% × 100%": a tile's share of the screen, centred in r if it fits */
static void
draw_share (CcTilingLayoutEditor *self, GtkSnapshot *snapshot, const CcTile *t,
            const graphene_rect_t *r, const GdkRGBA *color)
{
    g_autoptr(PangoLayout) layout = NULL;
    PangoAttrList *attrs;
    g_autofree char *text = NULL;
    PangoFontDescription *font;
    graphene_rect_t s = screen_rect (self);
    g_autofree char *w = percent (t->width), *h = percent (t->height);
    int pw, ph;

    for (int attempt = 0; attempt < 3; attempt++) {
        g_free (text);
        text = attempt == 0 ? g_strdup_printf ("%s%% × %s%%", w, h)
             : attempt == 1 ? g_strdup_printf ("%s%%\n%s%%", w, h)
             : g_strdup_printf ("%s×%s", w, h);

        g_clear_object (&layout);
        layout = gtk_widget_create_pango_layout (GTK_WIDGET (self), text);
        pango_layout_set_alignment (layout, PANGO_ALIGN_CENTER);
        font = pango_font_description_new ();
        pango_font_description_set_weight (font, PANGO_WEIGHT_SEMIBOLD);
        pango_font_description_set_absolute_size (font, CLAMP (s.size.width / 48.0, 8, 15) * PANGO_SCALE);
        pango_layout_set_font_description (layout, font);
        pango_font_description_free (font);
        attrs = pango_attr_list_new ();
        pango_attr_list_insert (attrs, pango_attr_font_features_new ("tnum"));
        pango_layout_set_attributes (layout, attrs);
        pango_attr_list_unref (attrs);

        pango_layout_get_pixel_size (layout, &pw, &ph);
        if (pw + 6 <= r->size.width && ph + 4 <= r->size.height)
            break;
        if (attempt == 2)
            return;
    }

    gtk_snapshot_save (snapshot);
    gtk_snapshot_translate (snapshot, &GRAPHENE_POINT_INIT (round (r->origin.x + (r->size.width - pw) / 2),
                                                            round (r->origin.y + (r->size.height - ph) / 2)));
    gtk_snapshot_append_layout (snapshot, layout, color);
    gtk_snapshot_restore (snapshot);
}

static graphene_rect_t
tile_rect (const graphene_rect_t *s, const CcTile *t, double gap)
{
    return GRAPHENE_RECT_INIT (s->origin.x + t->x * s->size.width + gap / 2,
                               s->origin.y + t->y * s->size.height + gap / 2,
                               t->width * s->size.width - gap,
                               t->height * s->size.height - gap);
}

static void
cc_tiling_layout_editor_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
    CcTilingLayoutEditor *self = CC_TILING_LAYOUT_EDITOR (widget);
    graphene_rect_t s = screen_rect (self);
    double gap = MAX (2.0, s.size.width / 120.0);
    double radius = MAX (2.0, s.size.width / 60.0);
    GdkRGBA fg, accent, tile_color, hover_color, frame_color, text_color;
    double lx = -1, ly = -1, pos = 0, from = 0, to = 0;
    LineKind line = LINE_NONE;
    int hovered = -1;

    gtk_widget_get_color (widget, &fg);
    accent = (GdkRGBA) { 0.21, 0.52, 0.89, 1 };
    tile_color = fg; tile_color.alpha = 0.12;
    hover_color = accent; hover_color.alpha = 0.35;
    frame_color = fg; frame_color.alpha = 0.06;
    text_color = fg; text_color.alpha = 0.75;

    {
        GskRoundedRect frame;

        gsk_rounded_rect_init_from_rect (&frame, &s, radius * 1.5);
        gtk_snapshot_push_rounded_clip (snapshot, &frame);
        gtk_snapshot_append_color (snapshot, &frame_color, &s);
        gtk_snapshot_pop (snapshot);
    }

    if (self->pointer_inside && self->editable) {
        line = line_at (self, self->pointer_x, self->pointer_y, &pos, &from, &to);
        if (line == LINE_NONE && self->drag_kind == LINE_NONE) {
            to_layout (self, self->pointer_x, self->pointer_y, &lx, &ly);
            hovered = tile_at (self, lx, ly);
        }
    }

    for (guint i = 0; i < self->tiles->len; i++) {
        CcTile *t = &g_array_index (self->tiles, CcTile, i);
        graphene_rect_t r = tile_rect (&s, t, gap);
        GskRoundedRect rr;
        CcTile a, b;

        if (r.size.width <= 0 || r.size.height <= 0)
            continue;

        gsk_rounded_rect_init_from_rect (&rr, &r, radius);
        gtk_snapshot_push_rounded_clip (snapshot, &rr);
        gtk_snapshot_append_color (snapshot, (int) i == hovered ? &hover_color : &tile_color, &r);
        gtk_snapshot_pop (snapshot);

        /* Where a click would split it, and the two tiles it would make */
        if ((int) i == hovered && split_parts (*t, lx, ly, splits_stacked (self), &a, &b)) {
            graphene_rect_t cut, ra = tile_rect (&s, &a, gap), rb = tile_rect (&s, &b, gap);

            if (splits_stacked (self))
                cut = GRAPHENE_RECT_INIT (r.origin.x, s.origin.y + b.y * s.size.height - 1, r.size.width, 2);
            else
                cut = GRAPHENE_RECT_INIT (s.origin.x + b.x * s.size.width - 1, r.origin.y, 2, r.size.height);
            gtk_snapshot_append_color (snapshot, &accent, &cut);
            if (self->editable) {
                draw_share (self, snapshot, &a, &ra, &text_color);
                draw_share (self, snapshot, &b, &rb, &text_color);
            }
        } else if (self->editable) {
            draw_share (self, snapshot, t, &r, &text_color);
        }
    }

    if (line != LINE_NONE || self->drag_kind != LINE_NONE) {
        graphene_rect_t bar;

        if (self->drag_kind != LINE_NONE) {
            line = self->drag_kind;
            from = self->drag_min;
            to = self->drag_max;
            /* the line has moved with the tiles: find it from the pointer */
            pos = line == LINE_VERTICAL
                ? CLAMP ((self->pointer_x - s.origin.x) / s.size.width, 0, 1)
                : CLAMP ((self->pointer_y - s.origin.y) / s.size.height, 0, 1);
        }

        if (line == LINE_VERTICAL)
            bar = GRAPHENE_RECT_INIT (s.origin.x + pos * s.size.width - 2, s.origin.y + from * s.size.height,
                                      4, (to - from) * s.size.height);
        else
            bar = GRAPHENE_RECT_INIT (s.origin.x + from * s.size.width, s.origin.y + pos * s.size.height - 2,
                                      (to - from) * s.size.width, 4);
        gtk_snapshot_append_color (snapshot, &accent, &bar);
    }
}

static void
cc_tiling_layout_editor_measure (GtkWidget *widget, GtkOrientation orientation, int for_size,
                                 int *minimum, int *natural, int *minimum_baseline, int *natural_baseline)
{
    CcTilingLayoutEditor *self = CC_TILING_LAYOUT_EDITOR (widget);
    int base = self->editable ? 680 : 128;

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = self->editable ? 240 : 96;
        *natural = base;
    } else {
        int width = for_size > 0 ? for_size : base;

        *minimum = *natural = (int) (width / ASPECT);
    }
}

static void
cc_tiling_layout_editor_finalize (GObject *object)
{
    CcTilingLayoutEditor *self = CC_TILING_LAYOUT_EDITOR (object);

    g_clear_pointer (&self->tiles, g_array_unref);
    g_clear_pointer (&self->drag_before, g_array_unref);
    g_clear_pointer (&self->undo, g_ptr_array_unref);
    g_clear_pointer (&self->redo, g_ptr_array_unref);

    G_OBJECT_CLASS (cc_tiling_layout_editor_parent_class)->finalize (object);
}

static void
cc_tiling_layout_editor_class_init (CcTilingLayoutEditorClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->finalize = cc_tiling_layout_editor_finalize;
    widget_class->snapshot = cc_tiling_layout_editor_snapshot;
    widget_class->measure = cc_tiling_layout_editor_measure;

    signals[CHANGED] = g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
cc_tiling_layout_editor_init (CcTilingLayoutEditor *self)
{
    self->tiles = g_array_new (FALSE, FALSE, sizeof (CcTile));
    self->undo = g_ptr_array_new_with_free_func ((GDestroyNotify) g_array_unref);
    self->redo = g_ptr_array_new_with_free_func ((GDestroyNotify) g_array_unref);
}

GtkWidget *
cc_tiling_layout_editor_new (gboolean editable)
{
    CcTilingLayoutEditor *self = g_object_new (CC_TYPE_TILING_LAYOUT_EDITOR, NULL);

    self->editable = editable;

    if (editable) {
        GtkGesture *click = gtk_gesture_click_new ();
        GtkGesture *drag = gtk_gesture_drag_new ();
        GtkEventController *motion = gtk_event_controller_motion_new ();
        GtkEventController *key = gtk_event_controller_key_new ();

        gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), 0);
        g_signal_connect (click, "pressed", G_CALLBACK (on_pressed), self);
        gtk_widget_add_controller (GTK_WIDGET (self), GTK_EVENT_CONTROLLER (click));

        g_signal_connect (drag, "drag-begin", G_CALLBACK (on_drag_begin), self);
        g_signal_connect (drag, "drag-update", G_CALLBACK (on_drag_update), self);
        g_signal_connect (drag, "drag-end", G_CALLBACK (on_drag_end), self);
        gtk_widget_add_controller (GTK_WIDGET (self), GTK_EVENT_CONTROLLER (drag));

        g_signal_connect (motion, "motion", G_CALLBACK (on_motion), self);
        g_signal_connect (motion, "leave", G_CALLBACK (on_leave), self);
        gtk_widget_add_controller (GTK_WIDGET (self), motion);

        g_signal_connect (key, "modifiers", G_CALLBACK (on_modifiers), self);
        gtk_widget_add_controller (GTK_WIDGET (self), key);
        gtk_widget_set_focusable (GTK_WIDGET (self), TRUE);
    }

    return GTK_WIDGET (self);
}

void
cc_tiling_layout_editor_set_tiles (CcTilingLayoutEditor *self, GArray *tiles)
{
    g_array_set_size (self->tiles, 0);
    g_array_append_vals (self->tiles, tiles->data, tiles->len);
    g_ptr_array_set_size (self->undo, 0);
    g_ptr_array_set_size (self->redo, 0);
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
cc_tiling_layout_editor_set_stacked (CcTilingLayoutEditor *self, gboolean stacked)
{
    self->stacked = stacked;
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

static void
step (CcTilingLayoutEditor *self, GPtrArray *from, GPtrArray *to)
{
    GArray *state;

    if (from->len == 0 || self->drag_kind != LINE_NONE)
        return;

    state = g_ptr_array_steal_index (from, from->len - 1);
    g_ptr_array_add (to, g_array_copy (self->tiles));
    g_array_set_size (self->tiles, 0);
    g_array_append_vals (self->tiles, state->data, state->len);
    g_array_unref (state);
    changed (self);
}

void
cc_tiling_layout_editor_undo (CcTilingLayoutEditor *self)
{
    step (self, self->undo, self->redo);
}

void
cc_tiling_layout_editor_redo (CcTilingLayoutEditor *self)
{
    step (self, self->redo, self->undo);
}

gboolean
cc_tiling_layout_editor_can_undo (CcTilingLayoutEditor *self)
{
    return self->undo->len > 0;
}

gboolean
cc_tiling_layout_editor_can_redo (CcTilingLayoutEditor *self)
{
    return self->redo->len > 0;
}

/* Returns: (transfer none) */
GArray *
cc_tiling_layout_editor_get_tiles (CcTilingLayoutEditor *self)
{
    return self->tiles;
}
