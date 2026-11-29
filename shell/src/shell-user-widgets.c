/*
 * ShellAvatar: a user's picture (or the default avatar icon), sized by the
 * icon-size style property and the display scale. The user is any object
 * with an "icon-file" property (an ActUser). Replaces Avatar in
 * js/ui/userWidget.js.
 *
 * ShellCapsLockWarning: "Caps lock is on" under password entries, sliding
 * in and out as Caps Lock changes. Replaces CapsLockWarning in
 * js/ui/shellEntry.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-user-widgets.h"

#define AVATAR_ICON_SIZE 64

static StThemeContext *
theme_context (void)
{
  return st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
}

static int
scale_factor (void)
{
  int scale;
  g_object_get (theme_context (), "scale-factor", &scale, NULL);
  return scale;
}

/* Avatar */

struct _ShellAvatar
{
  StBin parent_instance;
  GObject *user;
  int icon_size;
};

G_DEFINE_FINAL_TYPE (ShellAvatar, shell_avatar, ST_TYPE_BIN)

enum { PROP_0, PROP_USER, PROP_ICON_SIZE, N_PROPS };
static GParamSpec *props[N_PROPS];

/**
 * shell_avatar_update:
 * @self: a #ShellAvatar
 *
 * Reloads the user's picture.
 */
void
shell_avatar_update (ShellAvatar *self)
{
  g_autofree char *icon_file = NULL;
  int scale = scale_factor ();

  if (self->user && g_object_class_find_property (G_OBJECT_GET_CLASS (self->user), "icon-file"))
    {
      g_object_get (self->user, "icon-file", &icon_file, NULL);
      if (icon_file && !g_file_test (icon_file, G_FILE_TEST_EXISTS))
        g_clear_pointer (&icon_file, g_free);
    }

  clutter_actor_set_size (CLUTTER_ACTOR (self), self->icon_size * scale, self->icon_size * scale);

  if (icon_file)
    {
      g_autofree char *style = g_strdup_printf ("background-image: url(\"%s\"); background-size: cover;",
                                                icon_file);
      st_bin_set_child (ST_BIN (self), NULL);
      st_widget_add_style_class_name (ST_WIDGET (self), "user-avatar");
      st_widget_set_style (ST_WIDGET (self), style);
    }
  else
    {
      st_widget_set_style (ST_WIDGET (self), NULL);
      st_bin_set_child (ST_BIN (self),
                        g_object_new (ST_TYPE_ICON,
                                      "icon-name", "avatar-default-symbolic",
                                      "icon-size", self->icon_size,
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      NULL));
    }
}

static void
shell_avatar_style_changed (StWidget *widget)
{
  ShellAvatar *self = SHELL_AVATAR (widget);
  StThemeNode *node;
  double size;

  ST_WIDGET_CLASS (shell_avatar_parent_class)->style_changed (widget);

  node = st_widget_get_theme_node (widget);
  if (!st_theme_node_lookup_length (node, "icon-size", FALSE, &size))
    return;
  /* lookup_length is scaled; the icon size is not */
  self->icon_size = (int) (size / scale_factor ());
  shell_avatar_update (self);
}

static void
on_scale_changed (GObject *ctx, GParamSpec *pspec, ShellAvatar *self)
{
  shell_avatar_update (self);
}

static void
on_reactive_changed (ShellAvatar *self)
{
  gboolean reactive = clutter_actor_get_reactive (CLUTTER_ACTOR (self));
  st_widget_set_track_hover (ST_WIDGET (self), reactive);
  st_widget_set_can_focus (ST_WIDGET (self), reactive);
}

static void
shell_avatar_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellAvatar *self = SHELL_AVATAR (object);

  switch (prop_id)
    {
    case PROP_USER:
      g_set_object (&self->user, g_value_get_object (value));
      break;
    case PROP_ICON_SIZE:
      self->icon_size = g_value_get_int (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_avatar_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellAvatar *self = SHELL_AVATAR (object);

  switch (prop_id)
    {
    case PROP_USER:
      g_value_set_object (value, self->user);
      break;
    case PROP_ICON_SIZE:
      g_value_set_int (value, self->icon_size);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_avatar_constructed (GObject *object)
{
  ShellAvatar *self = SHELL_AVATAR (object);
  int scale = scale_factor ();

  G_OBJECT_CLASS (shell_avatar_parent_class)->constructed (object);

  clutter_actor_set_size (CLUTTER_ACTOR (self), self->icon_size * scale, self->icon_size * scale);
  g_signal_connect (self, "notify::reactive", G_CALLBACK (on_reactive_changed), NULL);
  on_reactive_changed (self);
  g_signal_connect_object (theme_context (), "notify::scale-factor", G_CALLBACK (on_scale_changed), self, 0);
}

static void
shell_avatar_dispose (GObject *object)
{
  g_clear_object (&SHELL_AVATAR (object)->user);
  G_OBJECT_CLASS (shell_avatar_parent_class)->dispose (object);
}

static void
shell_avatar_class_init (ShellAvatarClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_avatar_set_property;
  object_class->get_property = shell_avatar_get_property;
  object_class->constructed = shell_avatar_constructed;
  object_class->dispose = shell_avatar_dispose;
  ST_WIDGET_CLASS (klass)->style_changed = shell_avatar_style_changed;

  /**
   * ShellAvatar:user:
   *
   * The user (an object with an "icon-file" property, e.g. ActUser).
   */
  props[PROP_USER] = g_param_spec_object ("user", NULL, NULL, G_TYPE_OBJECT,
                                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  props[PROP_ICON_SIZE] = g_param_spec_int ("icon-size", NULL, NULL, 1, G_MAXINT, AVATAR_ICON_SIZE,
                                            G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_avatar_init (ShellAvatar *self)
{
  st_widget_set_style_class_name (ST_WIDGET (self), "user-icon");
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self), FALSE);
  clutter_actor_set_y_expand (CLUTTER_ACTOR (self), FALSE);
}

/**
 * shell_avatar_new:
 * @user: (nullable): the user, e.g. an ActUser
 * @icon_size: unscaled size in pixels (the style's icon-size wins)
 *
 * Returns: a new #ShellAvatar
 */
ShellAvatar *
shell_avatar_new (GObject *user, int icon_size)
{
  return g_object_new (SHELL_TYPE_AVATAR, "user", user, "icon-size", icon_size, NULL);
}

/* Caps lock warning */

struct _ShellCapsLockWarning
{
  StLabel parent_instance;
  ClutterKeymap *keymap;
  gulong state_id;
};

G_DEFINE_FINAL_TYPE (ShellCapsLockWarning, shell_caps_lock_warning, ST_TYPE_LABEL)

static void
caps_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (GPOINTER_TO_INT (data))
    clutter_actor_set_height (actor, -1);
}

static void
caps_sync (ShellCapsLockWarning *self, gboolean animate)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  gboolean on = clutter_keymap_get_caps_lock_state (self->keymap);
  gboolean nat_set;
  float height;
  g_auto (GValue) v = G_VALUE_INIT;
  guint duration = animate ? 200 : 0;

  clutter_actor_remove_all_transitions (actor);

  g_object_get (self, "natural-height-set", &nat_set, NULL);
  g_object_set (self, "natural-height-set", FALSE, NULL);
  clutter_actor_get_preferred_height (actor, -1, NULL, &height);
  g_object_set (self, "natural-height-set", nat_set, NULL);

  if (on)
    {
      clutter_actor_add_accessible_state (actor, ATK_STATE_SHOWING);
      clutter_actor_add_accessible_state (actor, ATK_STATE_VISIBLE);
    }
  else
    {
      clutter_actor_remove_accessible_state (actor, ATK_STATE_SHOWING);
      clutter_actor_remove_accessible_state (actor, ATK_STATE_VISIBLE);
    }

  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, on ? height : 0);
  shell_ease_property (actor, "height", &v, duration, CLUTTER_EASE_OUT_QUAD, caps_done, GINT_TO_POINTER (on));
  shell_ease_opacity (actor, on ? 255 : 0, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_caps_state_changed (ClutterKeymap *keymap, ShellCapsLockWarning *self)
{
  caps_sync (self, TRUE);
}

static void
on_mapped (ShellCapsLockWarning *self)
{
  if (clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    {
      if (!self->state_id)
        self->state_id = g_signal_connect (self->keymap, "state-changed",
                                           G_CALLBACK (on_caps_state_changed), self);
    }
  else
    {
      g_clear_signal_handler (&self->state_id, self->keymap);
    }
  caps_sync (self, FALSE);
}

static void
shell_caps_lock_warning_dispose (GObject *object)
{
  ShellCapsLockWarning *self = SHELL_CAPS_LOCK_WARNING (object);

  if (self->keymap)
    g_clear_signal_handler (&self->state_id, self->keymap);
  self->keymap = NULL;
  G_OBJECT_CLASS (shell_caps_lock_warning_parent_class)->dispose (object);
}

static void
shell_caps_lock_warning_class_init (ShellCapsLockWarningClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_caps_lock_warning_dispose;
}

static void
shell_caps_lock_warning_init (ShellCapsLockWarning *self)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));

  st_widget_set_style_class_name (ST_WIDGET (self), "caps-lock-warning-label");
  st_label_set_text (ST_LABEL (self), _("Caps lock is on"));
  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (text, TRUE);

  self->keymap = clutter_seat_get_keymap (clutter_backend_get_default_seat (backend));
  g_signal_connect (self, "notify::mapped", G_CALLBACK (on_mapped), NULL);
}

/**
 * shell_caps_lock_warning_new:
 *
 * Returns: a new #ShellCapsLockWarning
 */
ShellCapsLockWarning *
shell_caps_lock_warning_new (void)
{
  return g_object_new (SHELL_TYPE_CAPS_LOCK_WARNING, NULL);
}
