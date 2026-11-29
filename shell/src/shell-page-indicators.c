/*
 * The dots under the app grid and the emoji keyboard: one per page, the
 * current one larger and opaque, click to go to a page. Replaces
 * js/ui/pageIndicators.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>

#include "shell-ease.h"
#include "shell-page-indicators.h"

#define INACTIVE_OPACITY 128
#define INACTIVE_OPACITY_HOVER 255
#define INACTIVE_SCALE (2.0 / 3.0)
#define INACTIVE_SCALE_PRESSED 0.5

struct _ShellPageIndicators
{
  StBoxLayout parent_instance;

  int n_pages;
  double position;
  gboolean reactive;
};

G_DEFINE_FINAL_TYPE (ShellPageIndicators, shell_page_indicators, ST_TYPE_BOX_LAYOUT)

enum { PROP_0, PROP_N_PAGES, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { PAGE_ACTIVATED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void
update_indicator (ShellPageIndicators *self, StButton *indicator, int index)
{
  ClutterActor *dot = st_bin_get_child (ST_BIN (indicator));
  double progress = MAX (1 - fabs (self->position - index), 0);
  double inactive_scale = st_button_get_pressed (indicator) ? INACTIVE_SCALE_PRESSED : INACTIVE_SCALE;
  double inactive_opacity = st_widget_get_hover (ST_WIDGET (indicator)) ? INACTIVE_OPACITY_HOVER : INACTIVE_OPACITY;
  double scale = inactive_scale + (1 - inactive_scale) * progress;

  clutter_actor_set_scale (dot, scale, scale);
  clutter_actor_set_opacity (dot, (guint8) (inactive_opacity + (255 - inactive_opacity) * progress));
}

static int
index_of (ShellPageIndicators *self, ClutterActor *child)
{
  int i = 0;

  for (ClutterActor *c = clutter_actor_get_first_child (CLUTTER_ACTOR (self)); c; c = clutter_actor_get_next_sibling (c), i++)
    if (c == child)
      return i;
  return -1;
}

static void
on_clicked (StButton *indicator, int button, ShellPageIndicators *self)
{
  g_signal_emit (self, signals[PAGE_ACTIVATED], 0, index_of (self, CLUTTER_ACTOR (indicator)));
}

static void
on_state (StButton *indicator, GParamSpec *pspec, ShellPageIndicators *self)
{
  update_indicator (self, indicator, index_of (self, CLUTTER_ACTOR (indicator)));
}

void
shell_page_indicators_set_n_pages (ShellPageIndicators *self, int n_pages)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (self->n_pages == n_pages)
    return;

  while (self->n_pages < n_pages)
    {
      ClutterActor *dot = g_object_new (ST_TYPE_WIDGET, "style-class", "page-indicator-icon", NULL);
      StButton *indicator = g_object_new (ST_TYPE_BUTTON,
                                          "style-class", "page-indicator",
                                          "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_MIDDLE | ST_BUTTON_SECONDARY,
                                          "reactive", self->reactive,
                                          "child", dot,
                                          NULL);

      clutter_actor_set_pivot_point (dot, 0.5, 0.5);
      g_signal_connect (indicator, "clicked", G_CALLBACK (on_clicked), self);
      g_signal_connect (indicator, "notify::hover", G_CALLBACK (on_state), self);
      g_signal_connect (indicator, "notify::pressed", G_CALLBACK (on_state), self);
      clutter_actor_add_child (actor, CLUTTER_ACTOR (indicator));
      update_indicator (self, indicator, self->n_pages);
      self->n_pages++;
    }
  while (self->n_pages > n_pages)
    {
      clutter_actor_destroy (clutter_actor_get_last_child (actor));
      self->n_pages--;
    }

  shell_actor_set_visible (actor, self->n_pages > 1);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_N_PAGES]);
}

int
shell_page_indicators_get_n_pages (ShellPageIndicators *self)
{
  return self->n_pages;
}

/**
 * shell_page_indicators_set_current_position:
 * @position: the page shown, fractional while scrolling between pages
 */
void
shell_page_indicators_set_current_position (ShellPageIndicators *self, double position)
{
  int i = 0;

  self->position = position;
  for (ClutterActor *c = clutter_actor_get_first_child (CLUTTER_ACTOR (self)); c; c = clutter_actor_get_next_sibling (c), i++)
    update_indicator (self, ST_BUTTON (c), i);
}

/**
 * shell_page_indicators_set_indicators_reactive:
 * @reactive: whether the dots can be clicked
 */
void
shell_page_indicators_set_indicators_reactive (ShellPageIndicators *self, gboolean reactive)
{
  self->reactive = reactive;
  for (ClutterActor *c = clutter_actor_get_first_child (CLUTTER_ACTOR (self)); c; c = clutter_actor_get_next_sibling (c))
    clutter_actor_set_reactive (c, reactive);
}

/* Minimum height 0: hiding some dots when short of room is fine */
static void
shell_page_indicators_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  CLUTTER_ACTOR_CLASS (shell_page_indicators_parent_class)->get_preferred_height (actor, for_width, min, nat);
  if (min)
    *min = 0;
}

static void
shell_page_indicators_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  if (id == PROP_N_PAGES)
    g_value_set_int (value, SHELL_PAGE_INDICATORS (object)->n_pages);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
shell_page_indicators_class_init (ShellPageIndicatorsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_page_indicators_get_property;
  CLUTTER_ACTOR_CLASS (klass)->get_preferred_height = shell_page_indicators_get_preferred_height;

  props[PROP_N_PAGES] = g_param_spec_int ("n-pages", NULL, NULL, 0, G_MAXINT, 0,
                                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellPageIndicators::page-activated:
   * @page: the page clicked
   */
  signals[PAGE_ACTIVATED] = g_signal_new ("page-activated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                          0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
}

static void
shell_page_indicators_init (ShellPageIndicators *self)
{
  self->reactive = TRUE;
}

/**
 * shell_page_indicators_new:
 * @orientation: the direction the dots run in
 *
 * Returns: new page indicators
 */
ShellPageIndicators *
shell_page_indicators_new (ClutterOrientation orientation)
{
  gboolean vertical = orientation == CLUTTER_ORIENTATION_VERTICAL;

  return g_object_new (SHELL_TYPE_PAGE_INDICATORS,
                       "style-class", "page-indicators",
                       "orientation", orientation,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "x-align", vertical ? CLUTTER_ACTOR_ALIGN_END : CLUTTER_ACTOR_ALIGN_CENTER,
                       "y-align", vertical ? CLUTTER_ACTOR_ALIGN_CENTER : CLUTTER_ACTOR_ALIGN_END,
                       "reactive", TRUE,
                       "clip-to-allocation", TRUE,
                       NULL);
}
