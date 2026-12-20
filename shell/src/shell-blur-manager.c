/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellBlurManager:
 *
 * Built-in blur for shell surfaces.
 *
 * Panels, menus, banners, OSDs, switchers, dialogs and app folders get a
 * #MetaBackdropEffect: what is behind them shows through blurred, and the
 * `nitronic-blurred` style class makes their background translucent so it
 * can. Behind the overview each monitor shows its own desktop background,
 * blurred and dimmed within that monitor.
 *
 * Every group has its own switch in `io.github.bagel55.Nitronic.Shell.blur`;
 * nothing is blurred in high contrast, and a widget in the overview
 * (`:overview`) is not blurred again on top of the blurred overview.
 */

#include "config.h"

#include <meta/display.h>
#include <meta/meta-backdrop-effect.h>
#include <meta/meta-background-actor.h>
#include <meta/meta-background-content.h>
#include <meta/meta-background.h>
#include <st/st.h>

#include "shell-blur-effect.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-blur-manager.h"

#define BLUR_SCHEMA "io.github.bagel55.Nitronic.Shell.blur"
#define EFFECT_NAME "nitronic-blur"
#define BLURRED_CLASS "nitronic-blurred"

typedef struct
{
  ShellBlurManager *manager;
  ClutterActor *actor;
  ShellBlurTarget target;
} Target;

struct _ShellBlurManager
{
  GObject parent_instance;

  GSettings *settings;
  StSettings *st_settings;
  GList *targets;

  ClutterActor *overview_clone;   /* one blurred background per monitor */
  ClutterActor *background_group;
  guint sync_backgrounds_id;
};

G_DEFINE_FINAL_TYPE (ShellBlurManager, shell_blur_manager, G_TYPE_OBJECT)

static const char *
target_key (ShellBlurTarget target)
{
  switch (target)
    {
    case SHELL_BLUR_TARGET_PANEL:
      return "panel";
    case SHELL_BLUR_TARGET_POPUP:
      return "popups";
    case SHELL_BLUR_TARGET_NOTIFICATION:
      return "notifications";
    case SHELL_BLUR_TARGET_OSD:
      return "osds";
    case SHELL_BLUR_TARGET_SWITCHER:
      return "switchers";
    case SHELL_BLUR_TARGET_DIALOG:
      return "dialogs";
    case SHELL_BLUR_TARGET_APP_FOLDER:
      return "app-folders";
    }

  g_assert_not_reached ();
}

static gboolean
blur_allowed (ShellBlurManager *self)
{
  return !st_settings_get_high_contrast (self->st_settings) && g_settings_get_boolean (self->settings, "enabled");
}

static float
widget_corner_radius (ClutterActor *actor)
{
  StThemeNode *node;

  if (!ST_IS_WIDGET (actor))
    return 0.0f;

  node = st_widget_peek_theme_node (ST_WIDGET (actor));
  if (!node)
    return 0.0f;

  return MAX (st_theme_node_get_border_radius (node, ST_CORNER_TOPLEFT),
              st_theme_node_get_border_radius (node, ST_CORNER_BOTTOMRIGHT));
}

static void
apply_target (Target *t)
{
  ShellBlurManager *self = t->manager;
  ClutterEffect *effect = clutter_actor_get_effect (t->actor, EFFECT_NAME);
  gboolean blur = blur_allowed (self) &&
                  g_settings_get_boolean (self->settings, target_key (t->target));

  if (blur && ST_IS_WIDGET (t->actor) &&
      st_widget_has_style_pseudo_class (ST_WIDGET (t->actor), "overview"))
    blur = FALSE;

  /* Off is disabled, not removed: the top bar turns its blur off for every
   * overview open, and a new effect on the way out was a new effect and
   * effect list each time */
  if (!blur)
    {
      if (effect)
        clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (effect), FALSE);
      if (ST_IS_WIDGET (t->actor))
        st_widget_remove_style_class_name (ST_WIDGET (t->actor), BLURRED_CLASS);
      return;
    }

  if (!effect)
    {
      effect = meta_backdrop_effect_new ();
      clutter_actor_add_effect_with_name (t->actor, EFFECT_NAME, effect);
    }
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (effect), TRUE);

  meta_backdrop_effect_set_radius (META_BACKDROP_EFFECT (effect),
                                   g_settings_get_int (self->settings, "radius"));
  meta_backdrop_effect_set_corner_radius (META_BACKDROP_EFFECT (effect),
                                          t->target == SHELL_BLUR_TARGET_DIALOG
                                          ? 0.0f
                                          : widget_corner_radius (t->actor));

  if (ST_IS_WIDGET (t->actor))
    st_widget_add_style_class_name (ST_WIDGET (t->actor), BLURRED_CLASS);
}

static void
apply_overview (ShellBlurManager *self)
{
  ClutterActor *child;
  gboolean blur;

  if (!self->overview_clone)
    return;

  blur = blur_allowed (self) && g_settings_get_boolean (self->settings, "overview");
  shell_actor_set_visible (self->overview_clone, blur);

  for (child = clutter_actor_get_first_child (self->overview_clone);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      ClutterEffect *effect = clutter_actor_get_effect (child, EFFECT_NAME);

      shell_blur_effect_set_radius (SHELL_BLUR_EFFECT (effect),
                                    g_settings_get_int (self->settings, "radius"));
      shell_blur_effect_set_brightness (SHELL_BLUR_EFFECT (effect),
                                        g_settings_get_double (self->settings,
                                                               "overview-brightness"));
    }
}

static void
apply_all (ShellBlurManager *self)
{
  for (GList *l = self->targets; l; l = l->next)
    apply_target (l->data);

  apply_overview (self);
}

static void
on_style_changed (StWidget *widget,
                  Target   *t)
{
  apply_target (t);
}

static void
on_target_destroy (ClutterActor *actor,
                   Target       *t)
{
  /* The actor can still restyle while it's torn down: drop every handler
   * holding t before freeing it */
  g_signal_handlers_disconnect_by_data (actor, t);
  t->manager->targets = g_list_remove (t->manager->targets, t);
  g_free (t);
}

/**
 * shell_blur_manager_add:
 * @self: the #ShellBlurManager
 * @actor: the surface to blur behind
 * @target: which blur setting controls it
 *
 * Blurs what is behind @actor for as long as it exists, following the
 * blur settings. Its rounded corners are taken from its theme.
 */
void
shell_blur_manager_add (ShellBlurManager *self,
                        ClutterActor     *actor,
                        ShellBlurTarget   target)
{
  Target *t;

  g_return_if_fail (SHELL_IS_BLUR_MANAGER (self));
  g_return_if_fail (CLUTTER_IS_ACTOR (actor));

  for (GList *l = self->targets; l; l = l->next)
    if (((Target *) l->data)->actor == actor)
      return;

  t = g_new0 (Target, 1);
  t->manager = self;
  t->actor = actor;
  t->target = target;
  self->targets = g_list_prepend (self->targets, t);

  g_signal_connect (actor, "destroy", G_CALLBACK (on_target_destroy), t);
  if (ST_IS_WIDGET (actor))
    g_signal_connect_after (actor, "style-changed", G_CALLBACK (on_style_changed), t);

  apply_target (t);
}

/* A background actor per monitor, sharing each desktop background's
 * MetaBackground (so wallpaper changes and slideshows follow) and painted
 * on its own, not through the window culling that clips the desktop's.
 * Each is blurred by itself, so the blur samples only that monitor's
 * wallpaper: nothing bleeds across monitors or in from the edges.
 */
static gboolean
sync_overview_backgrounds (gpointer data)
{
  ShellBlurManager *self = data;
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ClutterActor *child;

  self->sync_backgrounds_id = 0;
  if (!self->overview_clone || !self->background_group)
    return G_SOURCE_REMOVE;

  clutter_actor_destroy_all_children (self->overview_clone);

  for (child = clutter_actor_get_first_child (self->background_group);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      ClutterContent *content = clutter_actor_get_content (child);
      g_autoptr (MetaBackground) background = NULL;
      ClutterEffect *effect;
      ClutterActor *copy;
      float x, y, width, height;
      int monitor;

      if (!META_IS_BACKGROUND_ACTOR (child) || !META_IS_BACKGROUND_CONTENT (content))
        continue;

      g_object_get (content, "background", &background, "monitor", &monitor, NULL);
      if (!background)
        continue;

      copy = meta_background_actor_new (display, monitor);
      meta_background_content_set_background (META_BACKGROUND_CONTENT (clutter_actor_get_content (copy)),
                                              background);
      clutter_actor_get_position (child, &x, &y);
      clutter_actor_get_size (child, &width, &height);
      clutter_actor_set_position (copy, x, y);
      clutter_actor_set_size (copy, width, height);

      effect = CLUTTER_EFFECT (shell_blur_effect_new ());
      shell_blur_effect_set_mode (SHELL_BLUR_EFFECT (effect), SHELL_BLUR_MODE_ACTOR);
      clutter_actor_add_effect_with_name (copy, EFFECT_NAME, effect);

      clutter_actor_add_child (self->overview_clone, copy);
    }

  apply_overview (self);
  return G_SOURCE_REMOVE;
}

static void
queue_sync_backgrounds (ShellBlurManager *self)
{
  if (!self->sync_backgrounds_id)
    {
      self->sync_backgrounds_id = g_idle_add (sync_overview_backgrounds, self);
      g_source_set_name_by_id (self->sync_backgrounds_id, "[nitronic-shell] blur sync overview backgrounds");
    }
}

/* A background removed with its monitor takes its copy with it now, not at
 * the idle sync: a frame before that would size the copy from a monitor the
 * display no longer has (monitor hotplug with the overview open; hotplug.c). */
static void
on_background_removed (ShellBlurManager *self)
{
  int n_monitors = meta_display_get_n_monitors (shell_global_get_display (shell_global_get ()));
  ClutterActor *copy, *next;

  for (copy = self->overview_clone ? clutter_actor_get_first_child (self->overview_clone) : NULL;
       copy;
       copy = next)
    {
      int monitor;

      next = clutter_actor_get_next_sibling (copy);
      g_object_get (clutter_actor_get_content (copy), "monitor", &monitor, NULL);
      if (monitor >= n_monitors)
        clutter_actor_destroy (copy);
    }
  queue_sync_backgrounds (self);
}

/**
 * shell_blur_manager_set_overview:
 * @self: the #ShellBlurManager
 * @overview_group: the overview's top-level group
 * @background_group: the desktop backgrounds to show blurred behind it
 *
 * Puts each monitor's desktop background, blurred and dimmed, at the
 * bottom of the overview.
 */
void
shell_blur_manager_set_overview (ShellBlurManager *self,
                                 ClutterActor     *overview_group,
                                 ClutterActor     *background_group)
{
  g_return_if_fail (SHELL_IS_BLUR_MANAGER (self));
  g_return_if_fail (self->overview_clone == NULL);

  self->overview_clone = clutter_actor_new ();
  clutter_actor_set_name (self->overview_clone, "nitronicOverviewBlur");
  g_object_add_weak_pointer (G_OBJECT (self->overview_clone),
                             (gpointer *) &self->overview_clone);
  self->background_group = background_group;
  g_object_add_weak_pointer (G_OBJECT (background_group),
                             (gpointer *) &self->background_group);

  clutter_actor_insert_child_below (overview_group, self->overview_clone, NULL);

  /* The desktop swaps background actors when the wallpaper or the
   * monitors change.
   */
  g_signal_connect_object (background_group, "child-added",
                           G_CALLBACK (queue_sync_backgrounds), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (background_group, "child-removed",
                           G_CALLBACK (on_background_removed), self, G_CONNECT_SWAPPED);
  queue_sync_backgrounds (self);

  apply_overview (self);
}

static void
on_changed (ShellBlurManager *self)
{
  apply_all (self);
}

static void
shell_blur_manager_dispose (GObject *object)
{
  ShellBlurManager *self = SHELL_BLUR_MANAGER (object);

  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_blur_manager_parent_class)->dispose (object);
}

static void
shell_blur_manager_class_init (ShellBlurManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_blur_manager_dispose;
}

static void
shell_blur_manager_init (ShellBlurManager *self)
{
  self->settings = g_settings_new (BLUR_SCHEMA);
  self->st_settings = st_settings_get ();

  g_signal_connect_swapped (self->settings, "changed",
                            G_CALLBACK (on_changed), self);
  g_signal_connect_object (self->st_settings, "notify::high-contrast",
                           G_CALLBACK (on_changed), self, G_CONNECT_SWAPPED);
}

/**
 * shell_blur_manager_get_default:
 *
 * Returns: (transfer none): the shell's #ShellBlurManager
 */
ShellBlurManager *
shell_blur_manager_get_default (void)
{
  static ShellBlurManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_BLUR_MANAGER, NULL);

  return instance;
}
