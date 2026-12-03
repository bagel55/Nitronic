/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The hotspot login window: when NetworkManager finds a captive portal, the
 * shell asks this D-Bus service to show the portal's login page. It follows
 * the page's redirects, asks the shell to recheck connectivity as the login
 * progresses (rate limited), shows whether the connection is secure, and
 * tells the shell when the login completed or was cancelled. Requests queue
 * up one window at a time.
 * Replaces js/portalHelper/main.js.
 */

#include "config.h"

#include <adwaita.h>
#include <glib/gi18n.h>
#include <webkit/webkit.h>

#define HELPER_APP_ID "io.github.bagel55.Nitronic.Shell.PortalHelper"
#define HELPER_INTERFACE "io.github.bagel55.Nitronic.Shell.PortalHelper"

typedef enum
{
  PORTAL_HELPER_RESULT_CANCELLED,
  PORTAL_HELPER_RESULT_COMPLETED,
  PORTAL_HELPER_RESULT_RECHECK,
} PortalHelperResult;

typedef enum
{
  SECURITY_LEVEL_NOT_YET_DETERMINED,
  SECURITY_LEVEL_SECURE,
  SECURITY_LEVEL_INSECURE,
} SecurityLevel;

typedef enum
{
  ZOOM_NORMAL,
  ZOOM_IN,
  ZOOM_OUT,
} ZoomAction;

#define HTTP_URI_FLAGS (G_URI_FLAGS_HAS_PASSWORD | \
                        G_URI_FLAGS_ENCODED_PATH | \
                        G_URI_FLAGS_ENCODED_QUERY | \
                        G_URI_FLAGS_ENCODED_FRAGMENT | \
                        G_URI_FLAGS_SCHEME_NORMALIZE | \
                        G_URI_FLAGS_PARSE_RELAXED)

/* NetworkManager's connectivity check, an outside service */
#define CONNECTIVITY_CHECK_HOST "nmcheck.gnome.org"
#define CONNECTIVITY_CHECK_URI "http://" CONNECTIVITY_CHECK_HOST
#define CONNECTIVITY_RECHECK_RATELIMIT_TIMEOUT (5 * G_USEC_PER_SEC)

static const char introspection_xml[] =
  "<node>"
  "  <interface name='" HELPER_INTERFACE "'>"
  "    <method name='Authenticate'>"
  "      <arg name='connection' type='o' direction='in'/>"
  "      <arg name='url' type='s' direction='in'/>"
  "      <arg name='timestamp' type='u' direction='in'/>"
  "    </method>"
  "    <method name='Close'>"
  "      <arg name='connection' type='o' direction='in'/>"
  "    </method>"
  "    <method name='Refresh'>"
  "      <arg name='connection' type='o' direction='in'/>"
  "    </method>"
  "    <signal name='StatusChanged'>"
  "      <arg type='o' name='connection'/>"
  "      <arg type='u' name='result'/>"
  "    </signal>"
  "  </interface>"
  "</node>";

/* The security button in the header bar */

#define PORTAL_TYPE_SECURITY_BUTTON (portal_security_button_get_type ())
G_DECLARE_FINAL_TYPE (PortalSecurityButton, portal_security_button,
                      PORTAL, SECURITY_BUTTON, GtkWidget)

struct _PortalSecurityButton
{
  GtkWidget parent_instance;

  GtkWidget *button;
  GtkWidget *secure_icon;
  GtkWidget *title_label;
  GtkWidget *description_label;
};

G_DEFINE_FINAL_TYPE (PortalSecurityButton, portal_security_button, GTK_TYPE_WIDGET)

static void
portal_security_button_dispose (GObject *object)
{
  PortalSecurityButton *self = PORTAL_SECURITY_BUTTON (object);

  g_clear_pointer (&self->button, gtk_widget_unparent);

  G_OBJECT_CLASS (portal_security_button_parent_class)->dispose (object);
}

static void
portal_security_button_class_init (PortalSecurityButtonClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  object_class->dispose = portal_security_button_dispose;
  gtk_widget_class_set_layout_manager_type (widget_class, GTK_TYPE_BIN_LAYOUT);
}

static void
portal_security_button_init (PortalSecurityButton *self)
{
  GtkWidget *popover, *vbox, *hbox;

  popover = gtk_popover_new ();
  self->button = gtk_menu_button_new ();
  gtk_menu_button_set_popover (GTK_MENU_BUTTON (self->button), popover);
  gtk_widget_set_parent (self->button, GTK_WIDGET (self));

  vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_top (vbox, 6);
  gtk_widget_set_margin_bottom (vbox, 6);
  gtk_widget_set_margin_start (vbox, 6);
  gtk_widget_set_margin_end (vbox, 6);
  gtk_popover_set_child (GTK_POPOVER (popover), vbox);

  hbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_halign (hbox, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (vbox), hbox);

  self->secure_icon = gtk_image_new ();
  gtk_box_append (GTK_BOX (hbox), self->secure_icon);
  g_object_bind_property (self->secure_icon, "icon-name",
                          self->button, "icon-name", G_BINDING_DEFAULT);

  self->title_label = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->title_label, "title");
  gtk_box_append (GTK_BOX (hbox), self->title_label);

  self->description_label = gtk_label_new (NULL);
  gtk_label_set_wrap (GTK_LABEL (self->description_label), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (self->description_label), 32);
  gtk_box_append (GTK_BOX (vbox), self->description_label);

  gtk_widget_set_visible (GTK_WIDGET (self), FALSE);
}

static void
portal_security_button_set_popover_title (PortalSecurityButton *self,
                                          const char           *title)
{
  gtk_label_set_text (GTK_LABEL (self->title_label), title);
}

static void
portal_security_button_set_security_level (PortalSecurityButton *self,
                                           SecurityLevel         level)
{
  switch (level)
    {
    case SECURITY_LEVEL_NOT_YET_DETERMINED:
      gtk_widget_set_visible (GTK_WIDGET (self), FALSE);
      break;
    case SECURITY_LEVEL_SECURE:
      gtk_widget_set_visible (GTK_WIDGET (self), TRUE);
      gtk_image_set_from_icon_name (GTK_IMAGE (self->secure_icon), "channel-secure-symbolic");
      gtk_label_set_label (GTK_LABEL (self->description_label),
                           _("Your connection seems to be secure"));
      break;
    case SECURITY_LEVEL_INSECURE:
      gtk_widget_set_visible (GTK_WIDGET (self), TRUE);
      gtk_image_set_from_icon_name (GTK_IMAGE (self->secure_icon), "channel-insecure-symbolic");
      gtk_label_set_label (GTK_LABEL (self->description_label),
                           _("Your connection to this hotspot login is not secure. Passwords or other information you enter on this page can be viewed by people nearby."));
      break;
    }
}

/* The login window */

typedef void (*StatusChangedFunc) (PortalHelperResult result,
                                   gpointer           user_data);

#define PORTAL_TYPE_WINDOW (portal_window_get_type ())
G_DECLARE_FINAL_TYPE (PortalWindow, portal_window, PORTAL, WINDOW, GtkApplicationWindow)

struct _PortalWindow
{
  GtkApplicationWindow parent_instance;

  PortalSecurityButton *secure_menu;
  WebKitNetworkSession *network_session;
  WebKitWebView *web_view;

  GUri *uri;
  char *original_url;
  gboolean original_url_was_check;
  gboolean ever_seen_redirect;

  gint64 last_recheck;
  guint recheck_timeout_id;

  StatusChangedFunc status_changed;
  gpointer status_changed_data;
};

G_DEFINE_FINAL_TYPE (PortalWindow, portal_window, GTK_TYPE_APPLICATION_WINDOW)

static void
portal_window_status_changed (PortalWindow       *self,
                              PortalHelperResult  result)
{
  self->status_changed (result, self->status_changed_data);
}

static void
portal_window_sync_uri (PortalWindow *self)
{
  const char *uri = webkit_web_view_get_uri (self->web_view);
  g_autofree char *host = NULL;
  g_autoptr (GError) error = NULL;

  if (uri && g_uri_split_network (uri, HTTP_URI_FLAGS, NULL, &host, NULL, &error))
    {
      portal_security_button_set_popover_title (self->secure_menu, host ? host : "");
      return;
    }

  if (uri)
    g_warning ("Portal helper: failed to parse Uri %s: %s", uri, error->message);
  portal_security_button_set_popover_title (self->secure_menu, "");
}

static void
on_load_changed (WebKitWebView   *view,
                 WebKitLoadEvent  load_event,
                 PortalWindow    *self)
{
  if (load_event == WEBKIT_LOAD_STARTED)
    {
      portal_security_button_set_security_level (self->secure_menu,
                                                 SECURITY_LEVEL_NOT_YET_DETERMINED);
    }
  else if (load_event == WEBKIT_LOAD_COMMITTED)
    {
      GTlsCertificateFlags errors = 0;
      GTlsCertificate *certificate = NULL;

      if (webkit_web_view_get_tls_info (view, &certificate, &errors) && errors == 0)
        portal_security_button_set_security_level (self->secure_menu, SECURITY_LEVEL_SECURE);
      else
        portal_security_button_set_security_level (self->secure_menu, SECURITY_LEVEL_INSECURE);
    }
}

static void
on_insecure_content_detected (WebKitWebView             *view,
                              WebKitInsecureContentEvent event,
                              PortalWindow              *self)
{
  portal_security_button_set_security_level (self->secure_menu, SECURITY_LEVEL_INSECURE);
}

static gboolean
on_load_failed_with_tls_errors (WebKitWebView        *view,
                                const char           *failing_uri,
                                GTlsCertificate      *certificate,
                                GTlsCertificateFlags  errors,
                                PortalWindow         *self)
{
  g_autoptr (GUri) uri = NULL;

  portal_security_button_set_security_level (self->secure_menu, SECURITY_LEVEL_INSECURE);

  /* Portals commonly intercept HTTPS with their own certificate; the page
   * shows as insecure and the user decides. */
  uri = g_uri_parse (failing_uri, HTTP_URI_FLAGS, NULL);
  if (!uri || !g_uri_get_host (uri))
    return FALSE;

  webkit_network_session_allow_tls_certificate_for_host (self->network_session, certificate,
                                                         g_uri_get_host (uri));
  webkit_web_view_load_uri (view, failing_uri);
  return TRUE;
}

static void
on_recheck_timeout (gpointer user_data)
{
  PortalWindow *self = user_data;

  self->recheck_timeout_id = 0;
  portal_window_status_changed (self, PORTAL_HELPER_RESULT_RECHECK);
}

static gboolean
on_decide_policy (WebKitWebView            *view,
                  WebKitPolicyDecision     *decision,
                  WebKitPolicyDecisionType  type,
                  PortalWindow             *self)
{
  WebKitNavigationAction *navigation_action;
  WebKitURIRequest *request;
  g_autoptr (GUri) uri = NULL;
  const char *host;

  if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE)
    return FALSE;

  navigation_action =
    webkit_navigation_policy_decision_get_navigation_action (WEBKIT_NAVIGATION_POLICY_DECISION (decision));
  request = webkit_navigation_action_get_request (navigation_action);

  if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION)
    {
      /* Even though the portal asks for a new window, navigate in this one.
       * Some portals open a window as their last login step and don't let
       * the user through if it's ignored. Popups can't take over the page:
       * only navigations the user started are followed. */
      if (webkit_navigation_action_is_user_gesture (navigation_action))
        webkit_web_view_load_request (view, request);

      webkit_policy_decision_ignore (decision);
      return TRUE;
    }

  if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION)
    return FALSE;

  uri = g_uri_parse (webkit_uri_request_get_uri (request), HTTP_URI_FLAGS, NULL);
  if (!uri)
    return FALSE;

  host = g_uri_get_host (uri);
  if (self->original_url_was_check && g_strcmp0 (host, g_uri_get_host (self->uri)) != 0)
    {
      if (g_strcmp0 (host, CONNECTIVITY_CHECK_HOST) == 0 && self->ever_seen_redirect)
        {
          /* back at the connectivity check: the login went through */
          webkit_policy_decision_ignore (decision);
          portal_window_status_changed (self, PORTAL_HELPER_RESULT_COMPLETED);
          return TRUE;
        }
      else if (g_strcmp0 (host, CONNECTIVITY_CHECK_HOST) != 0)
        {
          self->ever_seen_redirect = TRUE;
        }
    }

  /* The login may have finished here, but we can't tell. Ask the shell for
   * another connectivity check, rate limited: some portals redirect ten or
   * more times. */
  if (self->recheck_timeout_id == 0)
    {
      gint64 now = g_get_monotonic_time ();
      gint64 since_last = self->last_recheck ? now - self->last_recheck : 0;

      if (self->last_recheck == 0 || since_last > CONNECTIVITY_RECHECK_RATELIMIT_TIMEOUT)
        {
          self->last_recheck = now;
          portal_window_status_changed (self, PORTAL_HELPER_RESULT_RECHECK);
        }
      else
        {
          guint ms = (CONNECTIVITY_RECHECK_RATELIMIT_TIMEOUT - since_last) / 1000;

          self->recheck_timeout_id = g_timeout_add_once (ms, on_recheck_timeout, self);
          g_source_set_name_by_id (self->recheck_timeout_id, "[nitronic-shell] portal helper recheck");
        }
    }

  /* follow chained redirects, so the login goes on until the shell closes us */
  g_uri_unref (self->uri);
  self->uri = g_steal_pointer (&uri);

  webkit_policy_decision_use (decision);
  return TRUE;
}

static double
changed_zoom_level (double     zoom_level,
                    ZoomAction action)
{
  /* adapted from ephy-zoom.c */
  static const double zoom_steps[] = {
    0.30, 0.50, 0.67, 0.80, 0.90, 1.00, 1.10, 1.20, 1.33, 1.50, 1.70, 2.00, 2.40, 3.00,
  };
  int n = G_N_ELEMENTS (zoom_steps);
  int i = -1;

  if (action == ZOOM_NORMAL)
    return 1.0;

  for (int j = 0; j < n; j++)
    {
      if (zoom_steps[j] == zoom_level)
        {
          i = j;
          break;
        }
    }

  /* no exact match: the nearest step below */
  if (i < 0)
    {
      for (int j = n - 1; j >= 0; j--)
        {
          if (zoom_steps[j] < zoom_level)
            {
              i = j;
              break;
            }
        }
    }

  if (i < 0)
    return 1.0;

  if (action == ZOOM_OUT && i > 0)
    return zoom_steps[i - 1];
  if (action == ZOOM_IN && i < n - 1)
    return zoom_steps[i + 1];
  return zoom_level;
}

static void
portal_window_set_zoom (PortalWindow *self,
                        ZoomAction    action)
{
  double level = webkit_web_view_get_zoom_level (self->web_view);

  webkit_web_view_set_zoom_level (self->web_view, changed_zoom_level (level, action));
}

static void
zoom_in (GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
  portal_window_set_zoom (user_data, ZOOM_IN);
}

static void
zoom_out (GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
  portal_window_set_zoom (user_data, ZOOM_OUT);
}

static void
zoom_normal (GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
  portal_window_set_zoom (user_data, ZOOM_NORMAL);
}

static gboolean
portal_window_close_request (GtkWindow *window)
{
  PortalWindow *self = PORTAL_WINDOW (window);

  if (self->recheck_timeout_id)
    {
      portal_window_status_changed (self, PORTAL_HELPER_RESULT_RECHECK);
      g_clear_handle_id (&self->recheck_timeout_id, g_source_remove);
    }
  portal_window_status_changed (self, PORTAL_HELPER_RESULT_CANCELLED);

  return GTK_WINDOW_CLASS (portal_window_parent_class)->close_request (window);
}

static void
portal_window_dispose (GObject *object)
{
  PortalWindow *self = PORTAL_WINDOW (object);

  g_clear_handle_id (&self->recheck_timeout_id, g_source_remove);
  g_clear_object (&self->network_session);

  G_OBJECT_CLASS (portal_window_parent_class)->dispose (object);
}

static void
portal_window_finalize (GObject *object)
{
  PortalWindow *self = PORTAL_WINDOW (object);

  g_clear_pointer (&self->uri, g_uri_unref);
  g_free (self->original_url);

  G_OBJECT_CLASS (portal_window_parent_class)->finalize (object);
}

static void
portal_window_class_init (PortalWindowClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWindowClass *window_class = GTK_WINDOW_CLASS (klass);

  object_class->dispose = portal_window_dispose;
  object_class->finalize = portal_window_finalize;
  window_class->close_request = portal_window_close_request;
}

static void
portal_window_init (PortalWindow *self)
{
}

static PortalWindow *
portal_window_new (GtkApplication    *application,
                   const char        *url,
                   StatusChangedFunc  status_changed,
                   gpointer           status_changed_data)
{
  static const GActionEntry actions[] = {
    { "zoom-in", zoom_in },
    { "zoom-out", zoom_out },
    { "zoom-normal", zoom_normal },
  };
  g_autoptr (WebKitWebContext) web_context = NULL;
  PortalWindow *self;
  GtkWidget *headerbar;

  self = g_object_new (PORTAL_TYPE_WINDOW,
                       "application", application,
                       "title", _("Hotspot Login"),
                       "default-width", 600,
                       "default-height", 450,
                       NULL);
  self->status_changed = status_changed;
  self->status_changed_data = status_changed_data;

  g_action_map_add_action_entries (G_ACTION_MAP (self), actions, G_N_ELEMENTS (actions), self);

  headerbar = gtk_header_bar_new ();
  self->secure_menu = g_object_new (PORTAL_TYPE_SECURITY_BUTTON, NULL);
  gtk_header_bar_pack_start (GTK_HEADER_BAR (headerbar), GTK_WIDGET (self->secure_menu));
  gtk_window_set_titlebar (GTK_WINDOW (self), headerbar);

  self->original_url_was_check = !url || !*url;
  self->original_url = g_strdup (self->original_url_was_check ? CONNECTIVITY_CHECK_URI : url);
  self->uri = g_uri_parse (self->original_url, HTTP_URI_FLAGS, NULL);
  if (!self->uri)
    self->uri = g_uri_parse (CONNECTIVITY_CHECK_URI, HTTP_URI_FLAGS, NULL);

  self->network_session = webkit_network_session_new_ephemeral ();
  webkit_network_session_set_proxy_settings (self->network_session,
                                             WEBKIT_NETWORK_PROXY_MODE_NO_PROXY, NULL);

  web_context = webkit_web_context_new ();
  webkit_web_context_set_cache_model (web_context, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

  self->web_view = g_object_new (WEBKIT_TYPE_WEB_VIEW,
                                 "network-session", self->network_session,
                                 "web-context", web_context,
                                 NULL);
  g_signal_connect (self->web_view, "decide-policy", G_CALLBACK (on_decide_policy), self);
  g_signal_connect (self->web_view, "load-changed", G_CALLBACK (on_load_changed), self);
  g_signal_connect (self->web_view, "insecure-content-detected",
                    G_CALLBACK (on_insecure_content_detected), self);
  g_signal_connect (self->web_view, "load-failed-with-tls-errors",
                    G_CALLBACK (on_load_failed_with_tls_errors), self);
  webkit_web_view_load_uri (self->web_view, self->original_url);
  g_signal_connect_swapped (self->web_view, "notify::uri",
                            G_CALLBACK (portal_window_sync_uri), self);
  portal_window_sync_uri (self);

  gtk_window_set_child (GTK_WINDOW (self), GTK_WIDGET (self->web_view));
  gtk_window_maximize (GTK_WINDOW (self));
  gtk_window_present (GTK_WINDOW (self));

  return self;
}

static void
portal_window_refresh (PortalWindow *self)
{
  self->ever_seen_redirect = FALSE;
  webkit_web_view_load_uri (self->web_view, self->original_url);
}

/* The application */

#define PORTAL_TYPE_HELPER (portal_helper_get_type ())
G_DECLARE_FINAL_TYPE (PortalHelper, portal_helper, PORTAL, HELPER, AdwApplication)

typedef struct
{
  PortalHelper *helper;
  char *connection;
  char *url;
  PortalWindow *window;
  /* the user closed the window; the shell closes the request */
  gboolean closed;
} Request;

struct _PortalHelper
{
  AdwApplication parent_instance;

  GDBusNodeInfo *node_info;
  GDBusConnection *connection;
  guint object_id;

  GQueue queue;
};

G_DEFINE_FINAL_TYPE (PortalHelper, portal_helper, ADW_TYPE_APPLICATION)

static void
request_free (Request *request)
{
  if (request->window)
    {
      g_signal_handlers_disconnect_by_data (request->window, request);
      gtk_window_destroy (GTK_WINDOW (request->window));
    }
  g_free (request->connection);
  g_free (request->url);
  g_free (request);
}

static void
on_status_changed (PortalHelperResult result,
                   gpointer           user_data)
{
  Request *request = user_data;
  PortalHelper *helper = request->helper;

  if (!helper->connection)
    return;

  g_dbus_connection_emit_signal (helper->connection, NULL,
                                 g_application_get_dbus_object_path (G_APPLICATION (helper)),
                                 HELPER_INTERFACE, "StatusChanged",
                                 g_variant_new ("(ou)", request->connection, result), NULL);
}

static void
on_window_destroy (GtkWidget *window,
                   Request   *request)
{
  request->window = NULL;
  request->closed = TRUE;
}

static void
portal_helper_process_queue (PortalHelper *self)
{
  Request *top = g_queue_peek_head (&self->queue);

  if (!top || top->window || top->closed)
    return;

  top->window = portal_window_new (GTK_APPLICATION (self), top->url, on_status_changed, top);
  g_signal_connect (top->window, "destroy", G_CALLBACK (on_window_destroy), top);
}

static void
portal_helper_authenticate (PortalHelper *self,
                            const char   *connection,
                            const char   *url)
{
  Request *request = g_new0 (Request, 1);

  request->helper = self;
  request->connection = g_strdup (connection);
  request->url = g_strdup (url);
  g_queue_push_tail (&self->queue, request);

  portal_helper_process_queue (self);
}

static Request *
portal_helper_find (PortalHelper *self,
                    const char   *connection)
{
  for (GList *l = self->queue.head; l; l = l->next)
    {
      Request *request = l->data;

      if (g_str_equal (request->connection, connection))
        return request;
    }
  return NULL;
}

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  PortalHelper *self = user_data;
  const char *path;

  if (g_str_equal (method_name, "Authenticate"))
    {
      const char *url;
      guint32 timestamp;

      g_variant_get (parameters, "(&o&su)", &path, &url, &timestamp);
      portal_helper_authenticate (self, path, url);
    }
  else
    {
      Request *request;

      g_variant_get (parameters, "(&o)", &path);
      request = portal_helper_find (self, path);

      if (g_str_equal (method_name, "Close") && request)
        {
          g_queue_remove (&self->queue, request);
          request_free (request);
          portal_helper_process_queue (self);
        }
      else if (g_str_equal (method_name, "Refresh") && request && request->window)
        {
          portal_window_refresh (request->window);
        }
    }

  g_dbus_method_invocation_return_value (invocation, NULL);
}

static const GDBusInterfaceVTable interface_vtable = {
  .method_call = handle_method_call,
};

static gboolean
portal_helper_dbus_register (GApplication     *application,
                             GDBusConnection  *connection,
                             const char       *object_path,
                             GError          **error)
{
  PortalHelper *self = PORTAL_HELPER (application);

  self->object_id = g_dbus_connection_register_object (connection, object_path,
                                                       self->node_info->interfaces[0],
                                                       &interface_vtable, self, NULL, error);
  if (!self->object_id)
    return FALSE;

  self->connection = g_object_ref (connection);

  return G_APPLICATION_CLASS (portal_helper_parent_class)->dbus_register (application,
                                                                          connection,
                                                                          object_path,
                                                                          error);
}

static void
portal_helper_dbus_unregister (GApplication    *application,
                               GDBusConnection *connection,
                               const char      *object_path)
{
  PortalHelper *self = PORTAL_HELPER (application);

  if (self->object_id)
    g_dbus_connection_unregister_object (connection, self->object_id);
  self->object_id = 0;
  g_clear_object (&self->connection);

  G_APPLICATION_CLASS (portal_helper_parent_class)->dbus_unregister (application,
                                                                     connection,
                                                                     object_path);
}

static void
portal_helper_activate (GApplication *application)
{
  /* Launched by hand, for testing: show the default portal check. */
  portal_helper_authenticate (PORTAL_HELPER (application),
                              "/io/github/bagel55/Nitronic/Shell/PortalHelper/manual", "");
}

static void
close_active_window (GSimpleAction *action,
                     GVariant      *parameter,
                     gpointer       user_data)
{
  GtkWindow *window = gtk_application_get_active_window (GTK_APPLICATION (user_data));

  /* closing, unlike GNOME's destroying, tells the shell it was cancelled */
  if (window)
    gtk_window_close (window);
}

static void
portal_helper_startup (GApplication *application)
{
  static const GActionEntry actions[] = {
    { "quit", close_active_window },
  };
  static const char * const zoom_in_accels[] = {
    "<Primary>plus", "<Primary>KP_Add", "<Primary>equal", "ZoomIn", NULL
  };
  static const char * const zoom_out_accels[] = {
    "<Primary>minus", "<Primary>KP_Subtract", "ZoomOut", NULL
  };
  static const char * const zoom_normal_accels[] = { "<Primary>0", "<Primary>KP_0", NULL };
  static const char * const quit_accels[] = { "<Primary>q", "<Primary>w", NULL };
  GtkApplication *app = GTK_APPLICATION (application);

  G_APPLICATION_CLASS (portal_helper_parent_class)->startup (application);

  g_action_map_add_action_entries (G_ACTION_MAP (app), actions, G_N_ELEMENTS (actions), app);
  gtk_application_set_accels_for_action (app, "win.zoom-in", zoom_in_accels);
  gtk_application_set_accels_for_action (app, "win.zoom-out", zoom_out_accels);
  gtk_application_set_accels_for_action (app, "win.zoom-normal", zoom_normal_accels);
  gtk_application_set_accels_for_action (app, "app.quit", quit_accels);
}

static void
portal_helper_shutdown (GApplication *application)
{
  PortalHelper *self = PORTAL_HELPER (application);

  g_queue_clear_full (&self->queue, (GDestroyNotify) request_free);

  G_APPLICATION_CLASS (portal_helper_parent_class)->shutdown (application);
}

static void
portal_helper_finalize (GObject *object)
{
  PortalHelper *self = PORTAL_HELPER (object);

  g_clear_pointer (&self->node_info, g_dbus_node_info_unref);

  G_OBJECT_CLASS (portal_helper_parent_class)->finalize (object);
}

static void
portal_helper_class_init (PortalHelperClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GApplicationClass *application_class = G_APPLICATION_CLASS (klass);

  object_class->finalize = portal_helper_finalize;
  application_class->dbus_register = portal_helper_dbus_register;
  application_class->dbus_unregister = portal_helper_dbus_unregister;
  application_class->activate = portal_helper_activate;
  application_class->startup = portal_helper_startup;
  application_class->shutdown = portal_helper_shutdown;
}

static void
portal_helper_init (PortalHelper *self)
{
  g_autoptr (GError) error = NULL;

  self->node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  g_assert_no_error (error);
  g_queue_init (&self->queue);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (PortalHelper) helper = NULL;

  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);

  helper = g_object_new (PORTAL_TYPE_HELPER,
                         "application-id", HELPER_APP_ID,
                         "flags", G_APPLICATION_IS_SERVICE,
                         "inactivity-timeout", 30000,
                         NULL);

  return g_application_run (G_APPLICATION (helper), argc, argv);
}
