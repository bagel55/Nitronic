/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellAvatar: a user's picture (or the default avatar icon), sized by the
 * icon-size style property and the display scale. The user is any object
 * with an "icon-file" property (an ActUser). Replaces Avatar in
 * js/ui/userWidget.js.
 *
 * ShellUserWidget: a user's avatar above or beside their name; the real
 * name gives way to the user name when it doesn't fit. Replaces
 * js/ui/userWidget.js.
 *
 * ShellCapsLockWarning: "Caps lock is on" under password entries, sliding
 * in and out as Caps Lock changes. Replaces CapsLockWarning in
 * js/ui/shellEntry.js.
 */

#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-user-widgets.h"

#include <act/act.h>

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

/* The user's name: real name if it fits, user name otherwise */

#define SHELL_TYPE_USER_WIDGET_LABEL (shell_user_widget_label_get_type ())
G_DECLARE_FINAL_TYPE (ShellUserWidgetLabel, shell_user_widget_label,
                      SHELL, USER_WIDGET_LABEL, StWidget)

struct _ShellUserWidgetLabel
{
  StWidget parent_instance;
  ActUser *user;
  ClutterActor *real_name_label;
  ClutterActor *user_name_label;
  ClutterActor *current_label;
};

G_DEFINE_FINAL_TYPE (ShellUserWidgetLabel, shell_user_widget_label, ST_TYPE_WIDGET)

static void
user_widget_label_update (ShellUserWidgetLabel *self)
{
  gboolean loaded = act_user_is_loaded (self->user);

  st_label_set_text (ST_LABEL (self->real_name_label),
                     loaded ? act_user_get_real_name (self->user) : "");
  st_label_set_text (ST_LABEL (self->user_name_label),
                     loaded ? act_user_get_user_name (self->user) : "");
}

static void
shell_user_widget_label_allocate (ClutterActor          *actor,
                                  const ClutterActorBox *box)
{
  ShellUserWidgetLabel *self = SHELL_USER_WIDGET_LABEL (actor);
  ClutterActorBox child_box = { 0, };
  ClutterActor *hidden;
  float nat_real_width;

  clutter_actor_set_allocation (actor, box);

  clutter_actor_get_preferred_size (self->real_name_label, NULL, NULL, &nat_real_width, NULL);
  if (nat_real_width <= box->x2 - box->x1)
    {
      self->current_label = self->real_name_label;
      hidden = self->user_name_label;
    }
  else
    {
      self->current_label = self->user_name_label;
      hidden = self->real_name_label;
    }
  st_widget_set_label_actor (ST_WIDGET (self), self->current_label);

  clutter_actor_allocate (hidden, &child_box);
  clutter_actor_box_set_size (&child_box, box->x2 - box->x1, box->y2 - box->y1);
  clutter_actor_allocate (self->current_label, &child_box);
}

static void
shell_user_widget_label_paint (ClutterActor        *actor,
                               ClutterPaintContext *paint_context)
{
  ShellUserWidgetLabel *self = SHELL_USER_WIDGET_LABEL (actor);

  if (self->current_label)
    clutter_actor_paint (self->current_label, paint_context);
}

static void
shell_user_widget_label_dispose (GObject *object)
{
  ShellUserWidgetLabel *self = SHELL_USER_WIDGET_LABEL (object);

  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);

  G_OBJECT_CLASS (shell_user_widget_label_parent_class)->dispose (object);
}

static void
shell_user_widget_label_class_init (ShellUserWidgetLabelClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = shell_user_widget_label_dispose;
  actor_class->allocate = shell_user_widget_label_allocate;
  actor_class->paint = shell_user_widget_label_paint;
}

static void
shell_user_widget_label_init (ShellUserWidgetLabel *self)
{
}

static ClutterActor *
user_widget_label_new (ActUser *user)
{
  ShellUserWidgetLabel *self = g_object_new (SHELL_TYPE_USER_WIDGET_LABEL,
                                             "layout-manager", clutter_bin_layout_new (),
                                             NULL);

  self->user = g_object_ref (user);
  self->real_name_label = g_object_new (ST_TYPE_LABEL, "style-class", "user-widget-label",
                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->real_name_label);
  self->user_name_label = g_object_new (ST_TYPE_LABEL, "style-class", "user-widget-label",
                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->user_name_label);

  g_signal_connect_swapped (user, "notify::is-loaded", G_CALLBACK (user_widget_label_update), self);
  g_signal_connect_swapped (user, "changed", G_CALLBACK (user_widget_label_update), self);
  user_widget_label_update (self);

  return CLUTTER_ACTOR (self);
}

/* User widget */

struct _ShellUserWidget
{
  StBoxLayout parent_instance;
  ActUser *user;
  ClutterActor *avatar;
  ClutterActor *label;
};

G_DEFINE_FINAL_TYPE (ShellUserWidget, shell_user_widget, ST_TYPE_BOX_LAYOUT)

static void
user_widget_update (ShellUserWidget *self)
{
  shell_avatar_update (SHELL_AVATAR (self->avatar));
}

static void
shell_user_widget_dispose (GObject *object)
{
  ShellUserWidget *self = SHELL_USER_WIDGET (object);

  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);

  G_OBJECT_CLASS (shell_user_widget_parent_class)->dispose (object);
}

static void
shell_user_widget_class_init (ShellUserWidgetClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_user_widget_dispose;
}

static void
shell_user_widget_init (ShellUserWidget *self)
{
}

/**
 * shell_user_widget_new:
 * @user: (nullable): an #ActUser, or %NULL when the user name is asked for
 * @orientation: whether the name goes beside or below the avatar
 *
 * Returns: (transfer floating): a user widget
 */
ShellUserWidget *
shell_user_widget_new (GObject            *user,
                       ClutterOrientation  orientation)
{
  gboolean vertical = orientation == CLUTTER_ORIENTATION_VERTICAL;
  ShellUserWidget *self =
    g_object_new (SHELL_TYPE_USER_WIDGET,
                  "style-class", vertical ? "user-widget vertical" : "user-widget horizontal",
                  "orientation", orientation,
                  "x-align", vertical ? CLUTTER_ACTOR_ALIGN_CENTER : CLUTTER_ACTOR_ALIGN_START,
                  NULL);

  self->avatar = CLUTTER_ACTOR (shell_avatar_new (user, AVATAR_ICON_SIZE));
  clutter_actor_set_x_align (self->avatar, CLUTTER_ACTOR_ALIGN_CENTER);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->avatar);

  if (user)
    {
      self->user = g_object_ref (ACT_USER (user));
      self->label = user_widget_label_new (self->user);
      clutter_actor_add_child (CLUTTER_ACTOR (self), self->label);
      g_object_bind_property (self->label, "label-actor", self, "label-actor",
                              G_BINDING_SYNC_CREATE);

      g_signal_connect_swapped (user, "notify::is-loaded", G_CALLBACK (user_widget_update), self);
      g_signal_connect_swapped (user, "changed", G_CALLBACK (user_widget_update), self);
    }
  else
    {
      self->label = g_object_new (ST_TYPE_LABEL, "style-class", "user-widget-label",
                                  "text", "Empty User", "opacity", 0, NULL);
      clutter_actor_add_child (CLUTTER_ACTOR (self), self->label);
    }

  user_widget_update (self);
  return self;
}

void
shell_user_widget_hide_avatar (ShellUserWidget *self)
{
  clutter_actor_hide (self->avatar);
}

void
shell_user_widget_show_avatar (ShellUserWidget *self)
{
  clutter_actor_show (self->avatar);
}
