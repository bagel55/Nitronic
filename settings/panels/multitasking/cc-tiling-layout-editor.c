/*
 * A tiling layout, drawn as a small screen; editable:
 * click a tile to split it in two side by side (Shift: one above the other),
 * drag the line between tiles to resize them, right-click a tile to remove
 * it (the tiles next to it grow to fill its place).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <math.h>

#include "cc-tiling-layout-editor.h"

#define ASPECT (16.0 / 9.0)
#define EPS 0.002
#define MIN_SIZE 0.05
#define GRID 0.01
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
snap (double v)
{
    return round (v / GRID) * GRID;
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
split_tile (CcTilingLayoutEditor *self, int index, double lx, double ly, gboolean horizontal)
{
    CcTile t = g_array_index (self->tiles, CcTile, index);
    CcTile a = t, b = t;

    if (horizontal) {
        double at = snap (ly);

        if (at - t.y < MIN_SIZE || t.y + t.height - at < MIN_SIZE)
            return;
        a.height = at - t.y;
        b.y = at;
        b.height = t.y + t.height - at;
    } else {
        double at = snap (lx);

        if (at - t.x < MIN_SIZE || t.x + t.width - at < MIN_SIZE)
            return;
        a.width = at - t.x;
        b.x = at;
        b.width = t.x + t.width - at;
    }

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

    if (!self->editable || line_at (self, x, y, &pos, &from, &to) != LINE_NONE)
        return;

    to_layout (self, x, y, &lx, &ly);
    index = tile_at (self, lx, ly);
    if (index < 0)
        return;

    if (button == GDK_BUTTON_SECONDARY)
        remove_tile (self, index);
    else
        split_tile (self, index, lx, ly, (mods & GDK_SHIFT_MASK) != 0);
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

    p = CLAMP (snap (self->drag_pos + delta), lo, hi);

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

static void
cc_tiling_layout_editor_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
    CcTilingLayoutEditor *self = CC_TILING_LAYOUT_EDITOR (widget);
    graphene_rect_t s = screen_rect (self);
    double gap = MAX (2.0, s.size.width / 120.0);
    double radius = MAX (2.0, s.size.width / 60.0);
    GdkRGBA fg, accent, tile_color, hover_color, frame_color;
    double lx = -1, ly = -1, pos = 0, from = 0, to = 0;
    LineKind line = LINE_NONE;
    int hovered = -1;

    gtk_widget_get_color (widget, &fg);
    accent = (GdkRGBA) { 0.21, 0.52, 0.89, 1 };
    tile_color = fg; tile_color.alpha = 0.12;
    hover_color = accent; hover_color.alpha = 0.35;
    frame_color = fg; frame_color.alpha = 0.06;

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
        graphene_rect_t r = GRAPHENE_RECT_INIT (s.origin.x + t->x * s.size.width + gap / 2,
                                                s.origin.y + t->y * s.size.height + gap / 2,
                                                t->width * s.size.width - gap,
                                                t->height * s.size.height - gap);
        GskRoundedRect rr;

        if (r.size.width <= 0 || r.size.height <= 0)
            continue;

        gsk_rounded_rect_init_from_rect (&rr, &r, radius);
        gtk_snapshot_push_rounded_clip (snapshot, &rr);
        gtk_snapshot_append_color (snapshot, (int) i == hovered ? &hover_color : &tile_color, &r);
        gtk_snapshot_pop (snapshot);

        /* Where a click would split it */
        if ((int) i == hovered) {
            graphene_rect_t cut;

            if (self->shift)
                cut = GRAPHENE_RECT_INIT (r.origin.x, s.origin.y + snap (ly) * s.size.height - 1, r.size.width, 2);
            else
                cut = GRAPHENE_RECT_INIT (s.origin.x + snap (lx) * s.size.width - 1, r.origin.y, 2, r.size.height);
            gtk_snapshot_append_color (snapshot, &accent, &cut);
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
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

/* Returns: (transfer none) */
GArray *
cc_tiling_layout_editor_get_tiles (CcTilingLayoutEditor *self)
{
    return self->tiles;
}
