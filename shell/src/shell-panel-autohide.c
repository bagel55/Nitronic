/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellPanelAutohide:
 *
 * Shows the top bar only in the overview (the `panel-only-in-overview`
 * setting).
 *
 * While active, the bar slides up out of sight and reserves no screen
 * space, so windows use the whole height. It slides back in for the
 * overview, while one of its menus is open (e.g. opened from the keyboard),
 * and on the lock and login screens.
 */

#include "config.h"

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-panel-autohide.h"

#define SLIDE_TIME 200

struct _ShellPanelAutohide
{
  GObject parent_instance;

  ClutterActor *panel_box;
  StWidget *panel;
  GSettings *settings;

  gboolean active;
  gboolean revealed;
  int menus_open;
  guint slide_serial;
};

typedef struct
{
  ShellPanelAutohide *self;
  guint serial;
} SlideData;

enum
{
  PROP_0,
  PROP_ACTIVE,
  N_PROPS
};

static GParamSpec *props[N_PROPS] = { NULL, };

G_DEFINE_FINAL_TYPE (ShellPanelAutohide, shell_panel_autohide, G_TYPE_OBJECT)

static void
slide_done (ClutterActor *actor,
            gboolean      finished,
            gpointer      user_data)
{
  SlideData *data = user_data;
  ShellPanelAutohide *self = data->self;

  /* Even if the slide was cut short (not by a newer slide): only a reveal
   * may keep the bar shown.
   */
  if (data->serial == self->slide_serial && !self->revealed)
    {
      clutter_actor_set_translation (actor, 0.0f, -clutter_actor_get_height (actor), 0.0f);
      clutter_actor_hide (actor);
    }

  g_object_unref (self);
  g_free (data);
}

static void
update (ShellPanelAutohide *self,
        gboolean            animate)
{
  gboolean active;
  gboolean revealed;
  SlideData *data;

  if (!self->panel_box || !self->panel)
    return;

  active = g_settings_get_boolean (self->settings, "panel-only-in-overview");

  revealed = !active ||
             self->menus_open > 0 ||
             st_widget_has_style_pseudo_class (self->panel, "overview") ||
             st_widget_has_style_class_name (self->panel, "unlock-screen") ||
             st_widget_has_style_class_name (self->panel, "login-screen");

  if (active != self->active)
    {
      self->active = active;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ACTIVE]);
    }

  if (revealed == self->revealed)
    return;

  self->revealed = revealed;

  if (revealed)
    clutter_actor_show (self->panel_box);

  data = g_new0 (SlideData, 1);
  data->self = g_object_ref (self);
  data->serial = ++self->slide_serial;

  shell_ease_float (self->panel_box, "translation-y",
                    revealed ? 0.0f : -clutter_actor_get_height (self->panel_box),
                    animate ? SLIDE_TIME : 0,
                    CLUTTER_EASE_OUT_QUAD,
                    slide_done, data);
}

static void
on_style_changed (ShellPanelAutohide *self)
{
  update (self, TRUE);
}

static void
on_setting_changed (ShellPanelAutohide *self)
{
  update (self, TRUE);
}

static void
on_panel_height_changed (ShellPanelAutohide *self)
{
  if (!self->revealed)
    clutter_actor_set_translation (self->panel_box, 0.0f,
                                   -clutter_actor_get_height (self->panel_box), 0.0f);
}

/**
 * shell_panel_autohide_new:
 * @panel_box: the container the top bar sits in
 * @panel: the top bar
 *
 * Returns: (transfer full): a new #ShellPanelAutohide
 */
ShellPanelAutohide *
shell_panel_autohide_new (ClutterActor *panel_box,
                          StWidget     *panel)
{
  ShellPanelAutohide *self = g_object_new (SHELL_TYPE_PANEL_AUTOHIDE, NULL);

  self->panel_box = panel_box;
  self->panel = panel;
  g_object_add_weak_pointer (G_OBJECT (panel_box), (gpointer *) &self->panel_box);
  g_object_add_weak_pointer (G_OBJECT (panel), (gpointer *) &self->panel);

  g_signal_connect_object (panel, "style-changed",
                           G_CALLBACK (on_style_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (panel_box, "notify::height",
                           G_CALLBACK (on_panel_height_changed), self, G_CONNECT_SWAPPED);

  update (self, FALSE);

  return self;
}

/**
 * shell_panel_autohide_get_active:
 * @self: a #ShellPanelAutohide
 *
 * Returns: whether the bar is hidden outside the overview, so it must
 * not reserve screen space
 */
gboolean
shell_panel_autohide_get_active (ShellPanelAutohide *self)
{
  g_return_val_if_fail (SHELL_IS_PANEL_AUTOHIDE (self), FALSE);

  return self->active;
}

/**
 * shell_panel_autohide_hold:
 * @self: a #ShellPanelAutohide
 * @hold: %TRUE to show the bar at once, %FALSE to let it go again
 *
 * Shows the bar at once, without sliding, so a menu opened from the
 * keyboard has its button on screen; a menu that opened meanwhile keeps
 * it shown after the hold is let go.
 */
void
shell_panel_autohide_hold (ShellPanelAutohide *self,
                           gboolean            hold)
{
  g_return_if_fail (SHELL_IS_PANEL_AUTOHIDE (self));

  self->menus_open = MAX (0, self->menus_open + (hold ? 1 : -1));
  update (self, !hold);
}

/**
 * shell_panel_autohide_set_menu_open:
 * @self: a #ShellPanelAutohide
 * @open: whether one of the bar's menus opened or closed
 *
 * Keeps the bar shown while any of its menus is open.
 */
void
shell_panel_autohide_set_menu_open (ShellPanelAutohide *self,
                                    gboolean            open)
{
  g_return_if_fail (SHELL_IS_PANEL_AUTOHIDE (self));

  self->menus_open = MAX (0, self->menus_open + (open ? 1 : -1));
  update (self, TRUE);
}

static void
shell_panel_autohide_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellPanelAutohide *self = SHELL_PANEL_AUTOHIDE (object);

  switch (prop_id)
    {
    case PROP_ACTIVE:
      g_value_set_boolean (value, self->active);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_panel_autohide_dispose (GObject *object)
{
  ShellPanelAutohide *self = SHELL_PANEL_AUTOHIDE (object);

  if (self->panel_box)
    g_object_remove_weak_pointer (G_OBJECT (self->panel_box), (gpointer *) &self->panel_box);
  if (self->panel)
    g_object_remove_weak_pointer (G_OBJECT (self->panel), (gpointer *) &self->panel);
  self->panel_box = NULL;
  self->panel = NULL;
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_panel_autohide_parent_class)->dispose (object);
}

static void
shell_panel_autohide_class_init (ShellPanelAutohideClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_panel_autohide_get_property;
  object_class->dispose = shell_panel_autohide_dispose;

  /**
   * ShellPanelAutohide:active:
   *
   * Whether the bar is hidden outside the overview.
   */
  props[PROP_ACTIVE] =
    g_param_spec_boolean ("active", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS |
                          G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_panel_autohide_init (ShellPanelAutohide *self)
{
  self->revealed = TRUE;
  self->settings = g_object_ref (shell_global_get_settings (shell_global_get ()));
  g_signal_connect_object (self->settings, "changed::panel-only-in-overview",
                           G_CALLBACK (on_setting_changed), self, G_CONNECT_SWAPPED);
}
