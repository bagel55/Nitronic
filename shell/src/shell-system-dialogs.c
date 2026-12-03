/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Small system dialogs: "app is not responding" (MetaCloseDialog), shortcut
 * inhibition (MetaInhibitShortcutsDialog, remembered in the permission
 * store), the sticky/slow keys prompt and the first-login welcome/tour
 * prompt. Replaces
 * js/ui/closeDialog.js, js/ui/inhibitShortcutsDialog.js, js/ui/kbdA11yDialog.js
 * and js/ui/welcomeDialog.js.
 */

#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-enums.h>
#include <meta/prefs.h>

#include "shell-app-system.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-system-dialogs.h"
#include "shell-window-tracker.h"
#include "shell-schemas.h"

/* App is not responding */

#define FROZEN_WINDOW_BRIGHTNESS -0.3f
#define FROZEN_EFFECT_NAME "nitronic-frozen-window"
#define CLOSE_DIALOG_TRANSITION_TIME 150
#define ALIVE_TIMEOUT 5000

struct _ShellCloseDialog
{
  GObject parent_instance;

  MetaWindow *window;
  ShellDialog *dialog;
  guint alive_id;
  gulong shutdown_id;
};

static void close_dialog_iface_init (MetaCloseDialogInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellCloseDialog, shell_close_dialog, G_TYPE_OBJECT,
                               G_IMPLEMENT_INTERFACE (META_TYPE_CLOSE_DIALOG, close_dialog_iface_init))

enum { CPROP_0, CPROP_WINDOW };

static ClutterActor *
surface_actor (ShellCloseDialog *self)
{
  ClutterActor *window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (self->window));
  return window_actor ? clutter_actor_get_first_child (window_actor) : NULL;
}

static void
on_wait (gpointer data)
{
  meta_close_dialog_response (META_CLOSE_DIALOG (data), META_CLOSE_DIALOG_RESPONSE_WAIT);
}

static void
on_force_quit (gpointer data)
{
  meta_close_dialog_response (META_CLOSE_DIALOG (data), META_CLOSE_DIALOG_RESPONSE_FORCE_CLOSE);
}

static void
on_shutdown (ShellGlobal *global, gpointer data)
{
  on_wait (data);
}

static gboolean
check_alive (gpointer data)
{
  ShellCloseDialog *self = data;
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  meta_window_check_alive (self->window, meta_display_get_current_time_roundtrip (display));
  return G_SOURCE_CONTINUE;
}

/* The dialog is a child of the MetaWindowActor, which scales Wayland
 * clients' children by the geometry scale itself: undo it once. */
static void
update_scale (ShellCloseDialog *self)
{
  int scale;

  if (!self->dialog || meta_window_get_client_type (self->window) != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return;
  scale = shell_global_get_scale_factor (shell_global_get ());
  clutter_actor_set_scale (CLUTTER_ACTOR (self->dialog), 1.0 / scale, 1.0 / scale);
}

static void
on_scale_changed (GObject *ctx, GParamSpec *pspec, gpointer data)
{
  update_scale (data);
}

static void
ease_box_scale (ClutterActor *box, double to, ClutterAnimationMode mode,
                ShellEaseDone done, gpointer data)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, to);
  shell_ease_property (box, "scale-x", &v, CLOSE_DIALOG_TRANSITION_TIME, mode, NULL, NULL);
  shell_ease_property (box, "scale-y", &v, CLOSE_DIALOG_TRANSITION_TIME, mode, done, data);
}

static void
shell_close_dialog_show (MetaCloseDialog *dialog)
{
  ShellCloseDialog *self = SHELL_CLOSE_DIALOG (dialog);
  ShellGlobal *global = shell_global_get ();
  ClutterActor *window_actor, *surface, *box;
  ClutterEffect *effect;
  g_autoptr (ShellApp) app = NULL;
  g_autofree char *title = NULL;
  ShellMessageDialogContent *content;

  if (self->dialog)
    return;

  window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (self->window));
  if (!window_actor)
    return;

  meta_compositor_disable_unredirect (shell_global_get_compositor (shell_global_get ()));
  self->alive_id = g_timeout_add (ALIVE_TIMEOUT, check_alive, self);
  g_source_set_name_by_id (self->alive_id, "[nitronic-shell] close dialog check alive");

  /* Darken the surface, not the window actor, so the dialog stays bright */
  surface = surface_actor (self);
  effect = clutter_brightness_contrast_effect_new ();
  clutter_brightness_contrast_effect_set_brightness (CLUTTER_BRIGHTNESS_CONTRAST_EFFECT (effect),
                                                     FROZEN_WINDOW_BRIGHTNESS);
  clutter_actor_add_effect_with_name (surface, FROZEN_EFFECT_NAME, effect);

  self->dialog = shell_dialog_new (window_actor, "close-dialog");
  clutter_actor_set_size (CLUTTER_ACTOR (self->dialog),
                          clutter_actor_get_width (window_actor),
                          clutter_actor_get_height (window_actor));

  app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), self->window);
  /* Translators: %s is an application name */
  title = g_strdup_printf (_("“%s” Is Not Responding"), app ? shell_app_get_name (app) : "");
  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                          "title", title,
                          "description", _("You may choose to wait a short while for it to "
                                           "continue or force the app to quit entirely"),
                          NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_dialog_get_content_layout (self->dialog)),
                           CLUTTER_ACTOR (content));
  shell_dialog_add_button (self->dialog, _("Force Quit"), on_force_quit, self, NULL, 0, TRUE);
  shell_dialog_add_button (self->dialog, _("Wait"), on_wait, self, NULL, CLUTTER_KEY_Escape, FALSE);

  st_focus_manager_add_group (st_focus_manager_get_for_stage (shell_global_get_stage (global)),
                              ST_WIDGET (self->dialog));
  g_signal_connect_object (st_theme_context_get_for_stage (shell_global_get_stage (global)),
                           "notify::scale-factor", G_CALLBACK (on_scale_changed), self, 0);
  update_scale (self);

  self->shutdown_id = g_signal_connect (global, "shutdown", G_CALLBACK (on_shutdown), self);

  box = shell_dialog_get_box (self->dialog);
  clutter_actor_set_pivot_point (box, 0.5, 0.5);
  clutter_actor_set_scale (box, 0.8, 0.8);
  ease_box_scale (box, 1.0, CLUTTER_EASE_OUT_BACK, NULL, NULL);
}

static void
hidden_done (ClutterActor *box, gboolean finished, gpointer data)
{
  ClutterActor *dialog = data;

  shell_ease_destroy_actor (dialog, finished, NULL);
  g_object_unref (dialog);
}

static void
shell_close_dialog_hide (MetaCloseDialog *dialog)
{
  ShellCloseDialog *self = SHELL_CLOSE_DIALOG (dialog);
  ClutterActor *surface, *box;
  ShellDialog *d;

  if (!self->dialog)
    return;

  meta_compositor_enable_unredirect (shell_global_get_compositor (shell_global_get ()));
  g_clear_handle_id (&self->alive_id, g_source_remove);
  g_clear_signal_handler (&self->shutdown_id, shell_global_get ());

  d = g_steal_pointer (&self->dialog);
  box = shell_dialog_get_box (d);
  clutter_actor_remove_all_transitions (box);

  surface = surface_actor (self);
  if (surface)
    clutter_actor_remove_effect_by_name (surface, FROZEN_EFFECT_NAME);

  shell_dialog_make_inactive (d);
  shell_ease_opacity (box, 0, CLOSE_DIALOG_TRANSITION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  ease_box_scale (box, 0.8, CLUTTER_EASE_OUT_QUAD, hidden_done, g_object_ref (d));
}

static void
shell_close_dialog_focus (MetaCloseDialog *dialog)
{
  ShellCloseDialog *self = SHELL_CLOSE_DIALOG (dialog);
  ClutterActor *focus;

  if (!self->dialog)
    return;
  focus = clutter_stage_get_key_focus (shell_global_get_stage (shell_global_get ()));
  if (!focus || !clutter_actor_contains (CLUTTER_ACTOR (self->dialog), focus))
    clutter_actor_grab_key_focus (shell_dialog_get_initial_key_focus (self->dialog));
}

static void
close_dialog_iface_init (MetaCloseDialogInterface *iface)
{
  iface->show = shell_close_dialog_show;
  iface->hide = shell_close_dialog_hide;
  iface->focus = shell_close_dialog_focus;
}

static void
shell_close_dialog_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  if (prop_id == CPROP_WINDOW)
    SHELL_CLOSE_DIALOG (object)->window = g_value_get_object (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_close_dialog_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  if (prop_id == CPROP_WINDOW)
    g_value_set_object (value, SHELL_CLOSE_DIALOG (object)->window);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_close_dialog_dispose (GObject *object)
{
  shell_close_dialog_hide (META_CLOSE_DIALOG (object));
  G_OBJECT_CLASS (shell_close_dialog_parent_class)->dispose (object);
}

static void
shell_close_dialog_class_init (ShellCloseDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_close_dialog_set_property;
  object_class->get_property = shell_close_dialog_get_property;
  object_class->dispose = shell_close_dialog_dispose;
  g_object_class_override_property (object_class, CPROP_WINDOW, "window");
}

static void
shell_close_dialog_init (ShellCloseDialog *self)
{
}

/**
 * shell_close_dialog_new:
 * @window: the unresponsive window
 *
 * Returns: (transfer full): a new "not responding" dialog for @window
 */
MetaCloseDialog *
shell_close_dialog_new (MetaWindow *window)
{
  return g_object_new (SHELL_TYPE_CLOSE_DIALOG, "window", window, NULL);
}

/* Inhibit shortcuts */

#define PERMISSION_STORE_BUS "org.freedesktop.impl.portal.PermissionStore"
#define PERMISSION_STORE_PATH "/org/freedesktop/impl/portal/PermissionStore"
#define APP_PERMISSIONS_TABLE "gnome"
#define APP_PERMISSIONS_ID "shortcuts-inhibitor"

/* Apps trusted to inhibit without asking */
static const char * const inhibit_allowlist[] = { "org.gnome.Settings.desktop", NULL };

struct _ShellInhibitShortcutsDialog
{
  GObject parent_instance;

  MetaWindow *window;
  ShellModalDialog *dialog;
  GCancellable *cancellable;
};

static void inhibit_iface_init (MetaInhibitShortcutsDialogInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellInhibitShortcutsDialog, shell_inhibit_shortcuts_dialog, G_TYPE_OBJECT,
                               G_IMPLEMENT_INTERFACE (META_TYPE_INHIBIT_SHORTCUTS_DIALOG, inhibit_iface_init))

static ShellApp *
inhibit_app (ShellInhibitShortcutsDialog *self)
{
  return shell_window_tracker_get_window_app (shell_window_tracker_get_default (), self->window);
}

static gboolean
use_permission_store (ShellInhibitShortcutsDialog *self)
{
  g_autoptr (ShellApp) app = inhibit_app (self);
  return app && !shell_app_is_window_backed (app);
}

static void
save_permission (ShellInhibitShortcutsDialog *self, gboolean grant)
{
  const char *perms[] = { grant ? "GRANTED" : "DENIED", NULL };
  g_autoptr (ShellApp) app = NULL;
  GDBusConnection *bus;

  if (!use_permission_store (self))
    return;
  bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  if (!bus)
    return;
  app = inhibit_app (self);
  g_dbus_connection_call (bus, PERMISSION_STORE_BUS, PERMISSION_STORE_PATH, PERMISSION_STORE_BUS,
                          "SetPermission",
                          g_variant_new ("(sbss^as)", APP_PERMISSIONS_TABLE, TRUE, APP_PERMISSIONS_ID,
                                         shell_app_get_id (app), perms),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  g_object_unref (bus);
}

static void
emit_response (ShellInhibitShortcutsDialog *self, MetaInhibitShortcutsDialogResponse response)
{
  /* The compositor's response handler drops its reference, usually the
   * last one: keep self alive through the emission. Once disposed, the
   * dialog is closed by dispose. */
  g_autoptr (ShellInhibitShortcutsDialog) keep = g_object_ref (self);

  meta_inhibit_shortcuts_dialog_response (META_INHIBIT_SHORTCUTS_DIALOG (self), response);
  if (self->dialog)
    shell_modal_dialog_close (self->dialog);
}

static void
on_deny (gpointer data)
{
  save_permission (data, FALSE);
  emit_response (data, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_DENY);
}

static void
on_allow (gpointer data)
{
  save_permission (data, TRUE);
  emit_response (data, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_ALLOW);
}

static void
build_inhibit_dialog (ShellInhibitShortcutsDialog *self)
{
  g_autoptr (ShellApp) app = inhibit_app (self);
  const char *name = app ? shell_app_get_name (app) : meta_window_get_title (self->window);
  g_autofree char *description = NULL;
  g_autofree char *accel = NULL;
  ShellMessageDialogContent *content;

  /* Not destroyed on close: the window may ask again */
  self->dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, "destroy-on-close", FALSE, NULL);
  g_object_ref_sink (self->dialog);

  if (name && *name)
    /* Translators: %s is an application name like "Settings" */
    description = g_strdup_printf (_("The app %s wants to inhibit shortcuts"), name);
  else
    description = g_strdup (_("An app wants to inhibit shortcuts"));

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                          "title", _("Allow inhibiting shortcuts"),
                          "description", description,
                          NULL);

  accel = meta_prefs_get_keybinding_label ("restore-shortcuts");
  if (accel)
    {
      g_autofree char *text = NULL;
      StLabel *label;
      ClutterText *ctext;

      /* Translators: %s is a keyboard shortcut like "Super+x" */
      text = g_strdup_printf (_("You can restore shortcuts by pressing %s"), accel);
      label = g_object_new (ST_TYPE_LABEL, "text", text, "style-class", "message-dialog-description", NULL);
      ctext = CLUTTER_TEXT (st_label_get_clutter_text (label));
      clutter_text_set_ellipsize (ctext, PANGO_ELLIPSIZE_NONE);
      clutter_text_set_line_wrap (ctext, TRUE);
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (label));
    }

  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (self->dialog)),
                           CLUTTER_ACTOR (content));
  shell_modal_dialog_add_button (self->dialog, _("Deny"), on_deny, self, NULL, CLUTTER_KEY_Escape, FALSE);
  shell_modal_dialog_add_button (self->dialog, _("Allow"), on_allow, self, NULL, 0, TRUE);
}

static void
lookup_done (GObject *source, GAsyncResult *res, gpointer data)
{
  ShellInhibitShortcutsDialog *self;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GVariant) perms = NULL;
  g_autofree const char **values = NULL;
  g_autoptr (ShellApp) app = NULL;

  ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;
  self = data;

  if (!ret)
    {
      /* No permission store entry or no store: ask */
      shell_modal_dialog_open (self->dialog);
      return;
    }

  app = inhibit_app (self);
  perms = g_variant_get_child_value (ret, 0);
  if (!app || !g_variant_lookup (perms, shell_app_get_id (app), "^a&s", &values) || !values[0])
    shell_modal_dialog_open (self->dialog);
  else if (g_str_equal (values[0], "GRANTED"))
    emit_response (self, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_ALLOW);
  else
    emit_response (self, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_DENY);
}

static void
shell_inhibit_shortcuts_dialog_show (MetaInhibitShortcutsDialog *dialog)
{
  ShellInhibitShortcutsDialog *self = SHELL_INHIBIT_SHORTCUTS_DIALOG (dialog);
  g_autoptr (ShellApp) app = inhibit_app (self);
  g_autoptr (GDBusConnection) bus = NULL;

  if (app && g_strv_contains (inhibit_allowlist, shell_app_get_id (app)))
    {
      emit_response (self, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_ALLOW);
      return;
    }

  bus = use_permission_store (self) ? g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL) : NULL;
  if (!bus)
    {
      shell_modal_dialog_open (self->dialog);
      return;
    }

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  g_dbus_connection_call (bus, PERMISSION_STORE_BUS, PERMISSION_STORE_PATH, PERMISSION_STORE_BUS,
                          "Lookup", g_variant_new ("(ss)", APP_PERMISSIONS_TABLE, APP_PERMISSIONS_ID),
                          G_VARIANT_TYPE ("(a{sas}v)"), G_DBUS_CALL_FLAGS_NONE, -1,
                          self->cancellable, lookup_done, self);
}

static void
shell_inhibit_shortcuts_dialog_hide (MetaInhibitShortcutsDialog *dialog)
{
  ShellInhibitShortcutsDialog *self = SHELL_INHIBIT_SHORTCUTS_DIALOG (dialog);
  shell_modal_dialog_close (self->dialog);
}

static void
inhibit_iface_init (MetaInhibitShortcutsDialogInterface *iface)
{
  iface->show = shell_inhibit_shortcuts_dialog_show;
  iface->hide = shell_inhibit_shortcuts_dialog_hide;
}

static void
shell_inhibit_shortcuts_dialog_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  if (prop_id == CPROP_WINDOW)
    SHELL_INHIBIT_SHORTCUTS_DIALOG (object)->window = g_value_get_object (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_inhibit_shortcuts_dialog_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  if (prop_id == CPROP_WINDOW)
    g_value_set_object (value, SHELL_INHIBIT_SHORTCUTS_DIALOG (object)->window);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_inhibit_shortcuts_dialog_constructed (GObject *object)
{
  G_OBJECT_CLASS (shell_inhibit_shortcuts_dialog_parent_class)->constructed (object);
  build_inhibit_dialog (SHELL_INHIBIT_SHORTCUTS_DIALOG (object));
}

static void
shell_inhibit_shortcuts_dialog_dispose (GObject *object)
{
  ShellInhibitShortcutsDialog *self = SHELL_INHIBIT_SHORTCUTS_DIALOG (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->dialog)
    {
      if (shell_modal_dialog_get_state (self->dialog) == SHELL_MODAL_DIALOG_STATE_CLOSED)
        {
          clutter_actor_destroy (CLUTTER_ACTOR (self->dialog));
        }
      else
        {
          /* Let it fade out whole, then go. The buttons call back into self,
           * so they stop taking clicks and keys (both check reactive) rather
           * than vanish, which would make the dialog jump mid-fade. */
          shell_dialog_make_inactive (shell_modal_dialog_get_dialog_layout (self->dialog));
          g_signal_connect (self->dialog, "closed", G_CALLBACK (clutter_actor_destroy), NULL);
          shell_modal_dialog_close (self->dialog);
        }
      g_clear_object (&self->dialog);
    }
  G_OBJECT_CLASS (shell_inhibit_shortcuts_dialog_parent_class)->dispose (object);
}

static void
shell_inhibit_shortcuts_dialog_class_init (ShellInhibitShortcutsDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_inhibit_shortcuts_dialog_set_property;
  object_class->get_property = shell_inhibit_shortcuts_dialog_get_property;
  object_class->constructed = shell_inhibit_shortcuts_dialog_constructed;
  object_class->dispose = shell_inhibit_shortcuts_dialog_dispose;
  g_object_class_override_property (object_class, CPROP_WINDOW, "window");
}

static void
shell_inhibit_shortcuts_dialog_init (ShellInhibitShortcutsDialog *self)
{
}

/**
 * shell_inhibit_shortcuts_dialog_new:
 * @window: the window asking to inhibit shortcuts
 *
 * Returns: (transfer full): a new dialog
 */
MetaInhibitShortcutsDialog *
shell_inhibit_shortcuts_dialog_new (MetaWindow *window)
{
  return g_object_new (SHELL_TYPE_INHIBIT_SHORTCUTS_DIALOG, "window", window, NULL);
}

/* Sticky / slow keys toggled from the keyboard */

struct _ShellKbdA11yDialog
{
  GObject parent_instance;
  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellKbdA11yDialog, shell_kbd_a11y_dialog, G_TYPE_OBJECT)

typedef struct
{
  ShellKbdA11yDialog *self;
  ShellModalDialog *dialog;
  const char *key;
  gboolean value;
} KbdChoice;

static void
kbd_choice_run (gpointer data)
{
  KbdChoice *c = data;

  g_settings_set_boolean (c->self->settings, c->key, c->value);
  shell_modal_dialog_close (c->dialog);
}

static void
add_kbd_choice (ShellKbdA11yDialog *self, ShellModalDialog *dialog, const char *label,
                const char *key, gboolean value, gboolean is_escape, gboolean is_default)
{
  KbdChoice *c = g_new0 (KbdChoice, 1);

  c->self = self;
  c->dialog = dialog;
  c->key = key;
  c->value = value;
  shell_modal_dialog_add_button (dialog, label, kbd_choice_run, c, g_free,
                                 is_escape ? CLUTTER_KEY_Escape : 0, is_default);
}

static void
on_kbd_a11y_flags_changed (ClutterSeat *seat, guint new_flags, guint what_changed,
                           ShellKbdA11yDialog *self)
{
  ShellModalDialog *dialog;
  const char *title, *description, *key;
  gboolean enabled;

  if (what_changed & META_A11Y_SLOW_KEYS_ENABLED)
    {
      key = "slowkeys-enable";
      enabled = (new_flags & META_A11Y_SLOW_KEYS_ENABLED) != 0;
      title = enabled ? _("Slow Keys Turned On") : _("Slow Keys Turned Off");
      description = _("You just held down the Shift key for 8 seconds. This is the shortcut "
                      "for the Slow Keys feature, which affects the way your keyboard works.");
    }
  else if (what_changed & META_A11Y_STICKY_KEYS_ENABLED)
    {
      key = "stickykeys-enable";
      enabled = (new_flags & META_A11Y_STICKY_KEYS_ENABLED) != 0;
      title = enabled ? _("Sticky Keys Turned On") : _("Sticky Keys Turned Off");
      description = enabled
        ? _("You just pressed the Shift key 5 times in a row. This is the shortcut "
            "for the Sticky Keys feature, which affects the way your keyboard works.")
        : _("You just pressed two keys at once, or pressed the Shift key 5 times in a row. "
            "This turns off the Sticky Keys feature, which affects the way your keyboard works.");
    }
  else
    {
      return;
    }

  dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)),
                           g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                                         "title", title, "description", description, NULL));
  add_kbd_choice (self, dialog, enabled ? _("Leave On") : _("Turn On"), key, TRUE, !enabled, enabled);
  add_kbd_choice (self, dialog, enabled ? _("Turn Off") : _("Leave Off"), key, FALSE, enabled, !enabled);
  shell_modal_dialog_open (dialog);
}

static void
shell_kbd_a11y_dialog_dispose (GObject *object)
{
  g_clear_object (&SHELL_KBD_A11Y_DIALOG (object)->settings);
  G_OBJECT_CLASS (shell_kbd_a11y_dialog_parent_class)->dispose (object);
}

static void
shell_kbd_a11y_dialog_class_init (ShellKbdA11yDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_kbd_a11y_dialog_dispose;
}

static void
shell_kbd_a11y_dialog_init (ShellKbdA11yDialog *self)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  ClutterSeat *seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage))));

  self->settings = g_settings_new (A11Y_KEYBOARD_SCHEMA);
  g_signal_connect_object (seat, "kbd-a11y-flags-changed",
                           G_CALLBACK (on_kbd_a11y_flags_changed), self, 0);
}

/**
 * shell_kbd_a11y_dialog_new:
 *
 * Returns: (transfer full): the object that prompts when sticky or slow keys
 *   are toggled from the keyboard
 */
ShellKbdA11yDialog *
shell_kbd_a11y_dialog_new (void)
{
  return g_object_new (SHELL_TYPE_KBD_A11Y_DIALOG, NULL);
}

/* First-login welcome and tour */

struct _ShellWelcomeDialog
{
  ShellModalDialog parent_instance;
  ShellApp *tour_app;
};

G_DEFINE_FINAL_TYPE (ShellWelcomeDialog, shell_welcome_dialog, SHELL_TYPE_MODAL_DIALOG)

enum { TOUR_LAUNCHED, N_WSIGNALS };
static guint wsignals[N_WSIGNALS];

static char *
os_name (void)
{
  g_autofree char *pretty = g_get_os_info (G_OS_INFO_KEY_PRETTY_NAME);
  g_autofree char *name = NULL, *version = NULL;
  g_auto (GStrv) parts = NULL;

  if (pretty)
    return g_steal_pointer (&pretty);
  name = g_get_os_info (G_OS_INFO_KEY_NAME);
  version = g_get_os_info (G_OS_INFO_KEY_VERSION);
  if (name)
    return version ? g_strdup_printf ("%s %s", name, version) : g_steal_pointer (&name);
  parts = g_strsplit (PACKAGE_VERSION, ".", 2);
  return g_strdup_printf (_("Nitronic %s"), parts[0]);
}

static void
on_skip (gpointer data)
{
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (data));
}

static void
on_take_tour (gpointer data)
{
  ShellWelcomeDialog *self = data;
  g_autoptr (GError) error = NULL;

  if (!shell_app_launch (self->tour_app, 0, -1, SHELL_APP_LAUNCH_GPU_APP_PREF, &error))
    g_warning ("System dialogs: could not launch the tour: %s", error->message);
  g_signal_emit (self, wsignals[TOUR_LAUNCHED], 0);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static void
shell_welcome_dialog_constructed (GObject *object)
{
  ShellWelcomeDialog *self = SHELL_WELCOME_DIALOG (object);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (object);
  g_autofree char *name = os_name ();
  g_autofree char *title = g_strdup_printf (_("Welcome to %s"), name);
  ClutterActor *content;

  G_OBJECT_CLASS (shell_welcome_dialog_parent_class)->constructed (object);

  self->tour_app = shell_app_system_lookup_app (shell_app_system_get_default (), "org.gnome.Tour.desktop");
  if (self->tour_app)
    g_object_ref (self->tour_app);

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                          "title", title,
                          "description", _("If you want to learn your way around, check out the tour"),
                          NULL);
  clutter_actor_insert_child_at_index (content,
                                       g_object_new (ST_TYPE_WIDGET, "style-class", "welcome-dialog-image", NULL),
                                       0);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), content);

  shell_modal_dialog_add_button (dialog, _("Skip"), on_skip, self, NULL, CLUTTER_KEY_Escape, FALSE);
  shell_modal_dialog_add_button (dialog, _("Take Tour"), on_take_tour, self, NULL, 0, FALSE);
}

static void
shell_welcome_dialog_dispose (GObject *object)
{
  g_clear_object (&SHELL_WELCOME_DIALOG (object)->tour_app);
  G_OBJECT_CLASS (shell_welcome_dialog_parent_class)->dispose (object);
}

static void
shell_welcome_dialog_class_init (ShellWelcomeDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_welcome_dialog_constructed;
  object_class->dispose = shell_welcome_dialog_dispose;

  /**
   * ShellWelcomeDialog::tour-launched:
   *
   * The tour app was started.
   */
  wsignals[TOUR_LAUNCHED] = g_signal_new ("tour-launched", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                          0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_welcome_dialog_init (ShellWelcomeDialog *self)
{
}

/**
 * shell_welcome_dialog_new:
 *
 * Returns: (transfer none): a new welcome dialog, kept after closing.
 *   Open it with shell_welcome_dialog_present().
 */
ShellWelcomeDialog *
shell_welcome_dialog_new (void)
{
  return g_object_new (SHELL_TYPE_WELCOME_DIALOG,
                       "dialog-style-class", "welcome-dialog",
                       "destroy-on-close", FALSE,
                       NULL);
}

/**
 * shell_welcome_dialog_present:
 * @self: a #ShellWelcomeDialog
 *
 * Opens the dialog if the tour app is installed.
 *
 * Returns: whether it opened
 */
gboolean
shell_welcome_dialog_present (ShellWelcomeDialog *self)
{
  if (!self->tour_app)
    return FALSE;
  return shell_modal_dialog_open (SHELL_MODAL_DIALOG (self));
}
