/*
 * Permission and confirmation dialogs: "keep these display settings?",
 * location access (geoclue agent) and the access portal backend
 * (org.freedesktop.impl.portal.Access, used by xdg-desktop-portal and
 * remote desktop handover). Replace DisplayChangeDialog in
 * windowManager.js, GeolocationDialog in status/location.js and
 * accessDialog.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-check-box.h"
#include "shell-global.h"
#include "shell-permission-dialogs.h"
#include "shell-sender-checker.h"
#include "shell-window-tracker.h"

static void
add_content (ShellModalDialog *dialog, ClutterActor *content)
{
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), content);
}

static StLabel *
description_label (const char *text, gboolean wrap)
{
  StLabel *label = g_object_new (ST_TYPE_LABEL, "text", text,
                                 "style-class", "message-dialog-description", NULL);
  if (wrap)
    {
      ClutterText *t = CLUTTER_TEXT (st_label_get_clutter_text (label));
      clutter_text_set_ellipsize (t, PANGO_ELLIPSIZE_NONE);
      clutter_text_set_line_wrap (t, TRUE);
    }
  return label;
}

/* Keep these display settings? */

struct _ShellDisplayChangeDialog
{
  ShellModalDialog parent_instance;
  ShellWM *wm;
  ShellMessageDialogContent *content;
  int count_down;
  guint timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellDisplayChangeDialog, shell_display_change_dialog, SHELL_TYPE_MODAL_DIALOG)

static void
update_count_down (ShellDisplayChangeDialog *self)
{
  g_autofree char *text = g_strdup_printf (ngettext ("Settings changes will revert in %d second",
                                                     "Settings changes will revert in %d seconds",
                                                     self->count_down),
                                           self->count_down);
  g_object_set (self->content, "description", text, NULL);
}

static void
display_change_close (ShellDisplayChangeDialog *self)
{
  g_clear_handle_id (&self->timeout_id, g_source_remove);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static gboolean
display_change_tick (gpointer data)
{
  ShellDisplayChangeDialog *self = data;

  if (--self->count_down <= 0)
    {
      /* mutter reverts on its own timeout */
      self->timeout_id = 0;
      shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
      return G_SOURCE_REMOVE;
    }
  update_count_down (self);
  return G_SOURCE_CONTINUE;
}

static void
on_revert (gpointer data)
{
  ShellDisplayChangeDialog *self = data;
  shell_wm_complete_display_change (self->wm, FALSE);
  display_change_close (self);
}

static void
on_keep (gpointer data)
{
  ShellDisplayChangeDialog *self = data;
  shell_wm_complete_display_change (self->wm, TRUE);
  display_change_close (self);
}

static void
shell_display_change_dialog_dispose (GObject *object)
{
  ShellDisplayChangeDialog *self = SHELL_DISPLAY_CHANGE_DIALOG (object);
  g_clear_handle_id (&self->timeout_id, g_source_remove);
  G_OBJECT_CLASS (shell_display_change_dialog_parent_class)->dispose (object);
}

static void
shell_display_change_dialog_class_init (ShellDisplayChangeDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_display_change_dialog_dispose;
}

static void
shell_display_change_dialog_init (ShellDisplayChangeDialog *self)
{
}

/**
 * shell_display_change_dialog_new:
 * @wm: the #ShellWM to report the answer to
 *
 * Returns: (transfer none): a new dialog asking to keep a display change,
 *   counting down to mutter's revert timeout
 */
ShellDisplayChangeDialog *
shell_display_change_dialog_new (ShellWM *wm)
{
  ShellDisplayChangeDialog *self = g_object_new (SHELL_TYPE_DISPLAY_CHANGE_DIALOG, NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  MetaMonitorManager *mm = meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));

  self->wm = wm;
  self->count_down = meta_monitor_manager_get_display_configuration_timeout (mm);

  /* Translators: This string should be shorter than 30 characters */
  self->content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                                "title", _("Keep these display settings?"), NULL);
  update_count_down (self);
  add_content (dialog, CLUTTER_ACTOR (self->content));

  /* Translators: this and the following message should be limited in length,
     to avoid ellipsizing the labels. */
  shell_modal_dialog_add_button (dialog, _("Revert Settings"), on_revert, self, NULL, CLUTTER_KEY_Escape, FALSE);
  shell_modal_dialog_add_button (dialog, _("Keep Changes"), on_keep, self, NULL, 0, TRUE);

  self->timeout_id = g_timeout_add_seconds (1, display_change_tick, self);
  return self;
}

/* Location access */

#define GEOCLUE_ACCURACY_LEVEL_NONE 0

struct _ShellGeolocationDialog
{
  ShellModalDialog parent_instance;
  guint accuracy_level;
};

G_DEFINE_FINAL_TYPE (ShellGeolocationDialog, shell_geolocation_dialog, SHELL_TYPE_MODAL_DIALOG)

enum { GEO_RESPONSE, N_GEO_SIGNALS };
static guint geo_signals[N_GEO_SIGNALS];

static void
geo_respond (ShellGeolocationDialog *self, guint level)
{
  g_signal_emit (self, geo_signals[GEO_RESPONSE], 0, level);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static void
on_geo_deny (gpointer data)
{
  geo_respond (data, GEOCLUE_ACCURACY_LEVEL_NONE);
}

static void
on_geo_grant (gpointer data)
{
  ShellGeolocationDialog *self = data;
  geo_respond (self, self->accuracy_level);
}

static void
shell_geolocation_dialog_class_init (ShellGeolocationDialogClass *klass)
{
  /**
   * ShellGeolocationDialog::response:
   * @level: the granted geoclue accuracy level, 0 when denied
   */
  geo_signals[GEO_RESPONSE] = g_signal_new ("response", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                            0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
}

static void
shell_geolocation_dialog_init (ShellGeolocationDialog *self)
{
}

/**
 * shell_geolocation_dialog_new:
 * @app_name: the app asking
 * @reason: the app's stated reason
 * @accuracy_level: the geoclue accuracy level asked for
 *
 * Returns: (transfer none): a new location access dialog
 */
ShellGeolocationDialog *
shell_geolocation_dialog_new (const char *app_name,
                              const char *reason,
                              guint       accuracy_level)
{
  ShellGeolocationDialog *self = g_object_new (SHELL_TYPE_GEOLOCATION_DIALOG,
                                               "dialog-style-class", "geolocation-dialog", NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  /* Translators: %s is an application name */
  g_autofree char *description = g_strdup_printf (_("The app %s wants to access your location"), app_name);
  ClutterActor *content;
  StButton *deny;

  self->accuracy_level = accuracy_level;

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                          "title", _("Allow location access"),
                          "description", description, NULL);
  clutter_actor_add_child (content, CLUTTER_ACTOR (description_label (reason ? reason : "", TRUE)));
  clutter_actor_add_child (content, CLUTTER_ACTOR (description_label (
    _("Location access can be changed at any time from the privacy settings"), TRUE)));
  add_content (dialog, content);

  deny = shell_modal_dialog_add_button (dialog, _("Deny Access"), on_geo_deny, self, NULL, CLUTTER_KEY_Escape, FALSE);
  shell_modal_dialog_add_button (dialog, _("Grant Access"), on_geo_grant, self, NULL, 0, FALSE);
  shell_modal_dialog_set_initial_key_focus (dialog, CLUTTER_ACTOR (deny));
  return self;
}

/* Access portal */

enum { ACCESS_OK = 0, ACCESS_CANCEL = 1, ACCESS_CLOSED = 2 };

static const char access_xml[] =
  "<node>"
  " <interface name='org.freedesktop.impl.portal.Access'>"
  "  <method name='AccessDialog'>"
  "   <arg type='o' name='handle' direction='in'/>"
  "   <arg type='s' name='app_id' direction='in'/>"
  "   <arg type='s' name='parent_window' direction='in'/>"
  "   <arg type='s' name='title' direction='in'/>"
  "   <arg type='s' name='subtitle' direction='in'/>"
  "   <arg type='s' name='body' direction='in'/>"
  "   <arg type='a{sv}' name='options' direction='in'/>"
  "   <arg type='u' name='response' direction='out'/>"
  "   <arg type='a{sv}' name='results' direction='out'/>"
  "  </method>"
  " </interface>"
  "</node>";

static const char request_xml[] =
  "<node>"
  " <interface name='org.freedesktop.impl.portal.Request'>"
  "  <method name='Close'/>"
  " </interface>"
  "</node>";

static const char * const access_allowed_senders[] = {
  "org.gnome.RemoteDesktop.Handover",
  "org.freedesktop.impl.portal.desktop.nitronic",
  NULL
};

typedef struct
{
  ShellAccessPortal *portal;
  ShellModalDialog *dialog;
  GDBusMethodInvocation *invocation;
  GHashTable *choices;   /* id → ShellCheckBox */
  guint request_id;      /* exported Request object */
  guint response;
  gboolean responded;
} AccessRequest;

struct _ShellAccessPortal
{
  GObject parent_instance;
  GDBusNodeInfo *access_info, *request_info;
  guint registration_id;
  GDBusConnection *bus;
  ShellSenderChecker *checker;
  AccessRequest *current;
};

G_DEFINE_FINAL_TYPE (ShellAccessPortal, shell_access_portal, G_TYPE_OBJECT)

static void
access_request_unexport (AccessRequest *req)
{
  if (req->request_id)
    {
      g_dbus_connection_unregister_object (g_dbus_method_invocation_get_connection (req->invocation),
                                           req->request_id);
      req->request_id = 0;
    }
}

/* The reply goes out when the close animation is done */
static void
on_access_dialog_closed (ShellModalDialog *dialog, AccessRequest *req)
{
  GVariantBuilder results;

  g_variant_builder_init (&results, G_VARIANT_TYPE_VARDICT);
  if (req->response == ACCESS_OK)
    {
      GHashTableIter iter;
      gpointer id, check;

      g_hash_table_iter_init (&iter, req->choices);
      while (g_hash_table_iter_next (&iter, &id, &check))
        g_variant_builder_add (&results, "{sv}", id,
                               g_variant_new_string (st_button_get_checked (ST_BUTTON (check)) ? "true" : "false"));
    }
  g_dbus_method_invocation_return_value (req->invocation,
                                         g_variant_new ("(ua{sv})", req->response, &results));

  if (req->portal->current == req)
    req->portal->current = NULL;
  g_object_unref (req->invocation);
  g_hash_table_unref (req->choices);
  g_free (req);
}

static void
access_respond (AccessRequest *req, guint response)
{
  if (req->responded)
    return;
  req->responded = TRUE;
  req->response = response;
  access_request_unexport (req);
  g_signal_connect (req->dialog, "closed", G_CALLBACK (on_access_dialog_closed), req);
  shell_modal_dialog_close (req->dialog);
}

static void
on_access_deny (gpointer data)
{
  access_respond (data, ACCESS_CANCEL);
}

static void
on_access_grant (gpointer data)
{
  access_respond (data, ACCESS_OK);
}

static void
request_method_call (GDBusConnection *connection, const char *sender, const char *path,
                     const char *iface, const char *method, GVariant *params,
                     GDBusMethodInvocation *invocation, gpointer data)
{
  AccessRequest *req = data;

  if (g_strcmp0 (sender, g_dbus_method_invocation_get_sender (req->invocation)) != 0)
    {
      g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                     G_DBUS_ERROR_ACCESS_DENIED, "");
      return;
    }
  g_dbus_method_invocation_return_value (invocation, NULL);
  access_respond (req, ACCESS_CLOSED);
}

static const GDBusInterfaceVTable request_vtable = { request_method_call, NULL, NULL };

static void
access_dialog_show (ShellAccessPortal *self, GDBusMethodInvocation *invocation)
{
  const char *handle, *app_id, *parent, *title, *subtitle, *body;
  g_autoptr (GVariant) options = NULL;
  g_autoptr (GVariantIter) choices = NULL;
  const char *deny_label = NULL, *grant_label = NULL;
  ShellWindowTracker *tracker = shell_window_tracker_get_default ();
  ShellApp *focus_app;
  AccessRequest *req;
  ClutterActor *content;

  g_variant_get (g_dbus_method_invocation_get_parameters (invocation), "(&o&s&s&s&s&s@a{sv})",
                 &handle, &app_id, &parent, &title, &subtitle, &body, &options);

  if (self->current)
    {
      g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR, G_DBUS_ERROR_LIMITS_EXCEEDED,
                                                     "Already showing a system access dialog");
      return;
    }

  /* Only the focused app may ask */
  focus_app = shell_window_tracker_get_focus_app (tracker);
  if (*app_id)
    {
      g_autofree char *desktop_id = g_strconcat (app_id, ".desktop", NULL);
      if (!focus_app || g_strcmp0 (desktop_id, shell_app_get_id (focus_app)) != 0)
        {
          g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                                                         "Only the focused app is allowed to show a system access dialog");
          return;
        }
    }

  g_variant_lookup (options, "deny_label", "&s", &deny_label);
  g_variant_lookup (options, "grant_label", "&s", &grant_label);

  req = g_new0 (AccessRequest, 1);
  req->portal = self;
  req->invocation = g_object_ref (invocation);
  req->choices = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  req->dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, "dialog-style-class", "access-dialog", NULL);

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, "title", title, "description", subtitle, NULL);
  add_content (req->dialog, content);

  if (g_variant_lookup (options, "choices", "a(ssa(ss)s)", &choices))
    {
      const char *id, *name, *selected;
      GVariantIter *opts;

      while (g_variant_iter_next (choices, "(&s&sa(ss)&s)", &id, &name, &opts, &selected))
        {
          gboolean radio = g_variant_iter_n_children (opts) > 0;
          g_variant_iter_free (opts);
          if (!radio)   /* radio choices not supported, as before */
            {
              ShellCheckBox *check = shell_check_box_new (name);
              st_button_set_checked (ST_BUTTON (check), g_str_equal (selected, "true"));
              clutter_actor_add_child (content, CLUTTER_ACTOR (check));
              g_hash_table_insert (req->choices, g_strdup (id), check);
            }
        }
    }

  if (*body)
    {
      StLabel *label = description_label (body, TRUE);
      st_widget_set_style_class_name (ST_WIDGET (label), NULL);
      clutter_actor_set_x_align (CLUTTER_ACTOR (label), CLUTTER_ACTOR_ALIGN_CENTER);
      clutter_actor_add_child (content, CLUTTER_ACTOR (label));
    }

  shell_modal_dialog_add_button (req->dialog, deny_label && *deny_label ? deny_label : _("Deny"),
                                 on_access_deny, req, NULL, CLUTTER_KEY_Escape, FALSE);
  shell_modal_dialog_add_button (req->dialog, grant_label && *grant_label ? grant_label : _("Allow"),
                                 on_access_grant, req, NULL, 0, FALSE);

  self->current = req;
  if (shell_modal_dialog_open (req->dialog))
    {
      req->request_id = g_dbus_connection_register_object (g_dbus_method_invocation_get_connection (invocation),
                                                           handle, self->request_info->interfaces[0],
                                                           &request_vtable, req, NULL, NULL);
      return;
    }

  /* It couldn't take the screen: answer now rather than hold the portal
   * busy, refusing every later request, until the shell restarts */
  {
    ShellModalDialog *dialog = req->dialog;

    req->responded = TRUE;
    req->response = ACCESS_CANCEL;
    on_access_dialog_closed (dialog, req);   /* replies, clears current, frees req */
    clutter_actor_destroy (CLUTTER_ACTOR (dialog));
  }
}

static void
on_sender_checked (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GDBusMethodInvocation) invocation = data;
  g_autoptr (GError) error = NULL;
  ShellAccessPortal *self = g_object_get_data (G_OBJECT (invocation), "shell-access-portal");

  if (!shell_sender_checker_check_finish (SHELL_SENDER_CHECKER (source), res, &error))
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return;
    }
  access_dialog_show (self, invocation);
}

static void
access_method_call (GDBusConnection *connection, const char *sender, const char *path,
                    const char *iface, const char *method, GVariant *params,
                    GDBusMethodInvocation *invocation, gpointer data)
{
  ShellAccessPortal *self = data;

  g_object_set_data (G_OBJECT (invocation), "shell-access-portal", self);
  shell_sender_checker_check (self->checker, invocation, on_sender_checked, g_object_ref (invocation));
}

static const GDBusInterfaceVTable access_vtable = { access_method_call, NULL, NULL };

static void
shell_access_portal_dispose (GObject *object)
{
  ShellAccessPortal *self = SHELL_ACCESS_PORTAL (object);

  if (self->registration_id)
    g_dbus_connection_unregister_object (self->bus, self->registration_id);
  self->registration_id = 0;
  g_clear_object (&self->bus);
  g_clear_object (&self->checker);
  g_clear_pointer (&self->access_info, g_dbus_node_info_unref);
  g_clear_pointer (&self->request_info, g_dbus_node_info_unref);
  G_OBJECT_CLASS (shell_access_portal_parent_class)->dispose (object);
}

static void
shell_access_portal_class_init (ShellAccessPortalClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_access_portal_dispose;
}

static void
shell_access_portal_init (ShellAccessPortal *self)
{
  g_autoptr (GError) error = NULL;

  self->access_info = g_dbus_node_info_new_for_xml (access_xml, NULL);
  self->request_info = g_dbus_node_info_new_for_xml (request_xml, NULL);
  self->checker = shell_sender_checker_new (access_allowed_senders);
  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Access portal: no session bus: %s", error->message);
      return;
    }
  self->registration_id = g_dbus_connection_register_object (self->bus, "/org/freedesktop/portal/desktop",
                                                             self->access_info->interfaces[0],
                                                             &access_vtable, self, NULL, &error);
  if (!self->registration_id)
    g_warning ("Access portal: %s", error->message);
}

/**
 * shell_access_portal_new:
 *
 * Returns: (transfer full): the access portal backend, exported on the
 *   session bus at /org/freedesktop/portal/desktop
 */
ShellAccessPortal *
shell_access_portal_new (void)
{
  return g_object_new (SHELL_TYPE_ACCESS_PORTAL, NULL);
}
