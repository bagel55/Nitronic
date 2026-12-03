/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The notification banner shown at the top of the primary monitor: a queue of
 * notifications that asked for a banner, shown one at a time, expanded when
 * hovered and hidden after a timeout.
 */
#include "config.h"

#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/meta-backend.h>
#include <meta/meta-idle-monitor.h>

#include "shell-message-tray.h"

#include "shell-blur-manager.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-message.h"
#include "shell-monitor-constraint.h"
#include "shell-session-mode.h"
#include "shell-util.h"
#include "shell-wm.h"

#define SHELL_KEYBINDINGS_SCHEMA "io.github.bagel55.Nitronic.Shell.keybindings"

#define ANIMATION_TIME 200
#define NOTIFICATION_TIMEOUT 4000
#define HIDE_TIMEOUT 200
#define LONGER_HIDE_TIMEOUT 600
#define MAX_NOTIFICATIONS_IN_QUEUE 3
/* We delay hiding the banner if the pointer is within this many pixels of
 * where it left the banner. */
#define MOUSE_LEFT_ACTOR_THRESHOLD 20
#define IDLE_TIME 1000

enum
{
  PRESENCE_AVAILABLE,
  PRESENCE_INVISIBLE,
  PRESENCE_BUSY,
  PRESENCE_IDLE,
};

struct _ShellMessageTray
{
  StWidget parent_instance;

  ShellNotificationManager *manager;
  ShellSessionMode *session_mode;
  MetaIdleMonitor *idle_monitor;
  GDBusProxy *presence;
  GCancellable *cancellable;

  ClutterActor *banner_bin;
  ShellNotificationMessage *banner;
  ShellNotification *notification;
  GList *queue;

  /* focus grabbing for the banner */
  gboolean focused;
  ClutterActor *prev_key_focus;
  gulong key_focus_id;

  ShellMessageTrayState state;
  guint ease_serial;
  gboolean busy;
  gboolean banner_blocked;
  gboolean updating_state;
  gboolean update_pending;
  gboolean notification_expired;
  gboolean notification_removed;
  gboolean user_active_while_shown;
  gboolean use_longer_left_timeout;
  /* Whether the banner should expand; driven by hover, but with extra state
   * so that a banner popping up under the pointer isn't expanded at once. */
  gboolean pointer_in_notification;
  gboolean notification_hovered;

  guint notification_timeout_id;
  guint left_timeout_id;
  int left_mouse_x, left_mouse_y;
  int show_mouse_x, show_mouse_y;
  int last_seen_mouse_x, last_seen_mouse_y;
};

G_DEFINE_FINAL_TYPE (ShellMessageTray, shell_message_tray, ST_TYPE_WIDGET)

enum
{
  PROP_0,
  PROP_QUEUE_COUNT,
  PROP_BANNER_ALIGNMENT,
  PROP_BANNER_BLOCKED,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

enum
{
  QUEUE_CHANGED,
  SOURCE_ADDED,
  SOURCE_REMOVED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

static void update_state (ShellMessageTray *self);
static void update_notification_timeout (ShellMessageTray *self, guint timeout);

static void
queue_changed (ShellMessageTray *self)
{
  g_signal_emit (self, signals[QUEUE_CHANGED], 0);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_QUEUE_COUNT]);
}

static ClutterStage *
get_stage (void)
{
  return shell_global_get_stage (shell_global_get ());
}

static void
get_pointer (int *x, int *y)
{
  shell_global_get_pointer (shell_global_get (), x, y, NULL);
}

static MetaCompositor *
get_compositor (void)
{
  return meta_display_get_compositor (shell_global_get_display (shell_global_get ()));
}

/* Focus grabber */

static void
on_prev_focus_destroy (ShellMessageTray *self)
{
  self->prev_key_focus = NULL;
}

static gboolean
focus_ungrabbed (ShellMessageTray *self)
{
  if (!self->focused)
    return FALSE;

  if (self->prev_key_focus)
    g_signal_handlers_disconnect_by_func (self->prev_key_focus, on_prev_focus_destroy, self);
  g_clear_signal_handler (&self->key_focus_id, get_stage ());
  self->focused = FALSE;
  return TRUE;
}

static void
on_key_focus_changed (ShellMessageTray *self)
{
  ClutterActor *focus = clutter_stage_get_key_focus (get_stage ());

  if (!focus || !clutter_actor_contains (self->banner_bin, focus))
    focus_ungrabbed (self);
}

static void
grab_focus (ShellMessageTray *self)
{
  ClutterStage *stage = get_stage ();

  if (self->focused)
    return;

  self->prev_key_focus = clutter_stage_get_key_focus (stage);
  if (self->prev_key_focus)
    g_signal_connect_swapped (self->prev_key_focus, "destroy",
                              G_CALLBACK (on_prev_focus_destroy), self);

  self->key_focus_id = g_signal_connect_swapped (stage, "notify::key-focus",
                                                 G_CALLBACK (on_key_focus_changed), self);

  if (!st_widget_navigate_focus (ST_WIDGET (self->banner_bin), NULL, ST_DIR_TAB_FORWARD, FALSE))
    clutter_actor_grab_key_focus (self->banner_bin);

  self->focused = TRUE;
}

static void
ungrab_focus (ShellMessageTray *self)
{
  ClutterStage *stage = get_stage ();
  ClutterActor *prev = self->prev_key_focus;

  if (!focus_ungrabbed (self))
    return;

  if (prev)
    {
      clutter_stage_set_key_focus (stage, prev);
      self->prev_key_focus = NULL;
    }
  else
    {
      ClutterActor *focus = clutter_stage_get_key_focus (stage);

      if (focus && clutter_actor_contains (self->banner_bin, focus))
        clutter_stage_set_key_focus (stage, NULL);
    }
}

/* Banner */

static gboolean
is_critical (ShellNotification *notification)
{
  return shell_notification_get_urgency (notification) == SHELL_NOTIFICATION_URGENCY_CRITICAL;
}

static void
expand_banner (ShellMessageTray *self, gboolean auto_expanding)
{
  /* Don't animate or focus banners that expand on their own. */
  shell_message_expand (SHELL_MESSAGE (self->banner), !auto_expanding);
  if (!auto_expanding)
    grab_focus (self);
}

static void
reset_left_timeout (ShellMessageTray *self)
{
  self->use_longer_left_timeout = FALSE;
  if (self->left_timeout_id)
    {
      g_clear_handle_id (&self->left_timeout_id, g_source_remove);
      self->left_mouse_x = -1;
      self->left_mouse_y = -1;
    }
}

static void
on_notification_timeout (gpointer data)
{
  ShellMessageTray *self = data;
  int x, y;

  self->notification_timeout_id = 0;
  get_pointer (&x, &y);

  if (y < self->last_seen_mouse_y - 10 && !self->notification_hovered)
    {
      /* The pointer is moving towards the banner: keep it a bit longer. */
      update_notification_timeout (self, 1000);
    }
  else if (self->use_longer_left_timeout && !self->left_timeout_id &&
           (x != self->last_seen_mouse_x || y != self->last_seen_mouse_y))
    {
      /* The banner popped up under the pointer, which is moving inside it. */
      update_notification_timeout (self, 1000);
    }
  else
    {
      update_state (self);
    }

  self->last_seen_mouse_x = x;
  self->last_seen_mouse_y = y;
}

static void
update_notification_timeout (ShellMessageTray *self, guint timeout)
{
  g_clear_handle_id (&self->notification_timeout_id, g_source_remove);
  if (timeout > 0)
    {
      self->notification_timeout_id =
        g_timeout_add_once (timeout, on_notification_timeout, self);
      g_source_set_name_by_id (self->notification_timeout_id,
                               "[nitronic-shell] notification timeout");
    }
}

static void
on_left_timeout (gpointer data)
{
  ShellMessageTray *self = data;
  int x, y;

  get_pointer (&x, &y);
  self->left_timeout_id = 0;

  /* Extend the timeout once if the pointer stayed close to where it left. */
  if (self->left_mouse_x > -1 &&
      y < self->left_mouse_y + MOUSE_LEFT_ACTOR_THRESHOLD &&
      y > self->left_mouse_y - MOUSE_LEFT_ACTOR_THRESHOLD &&
      x < self->left_mouse_x + MOUSE_LEFT_ACTOR_THRESHOLD &&
      x > self->left_mouse_x - MOUSE_LEFT_ACTOR_THRESHOLD)
    {
      self->left_mouse_x = -1;
      self->left_timeout_id = g_timeout_add_once (LONGER_HIDE_TIMEOUT, on_left_timeout, self);
      g_source_set_name_by_id (self->left_timeout_id, "[nitronic-shell] notification left");
    }
  else
    {
      self->use_longer_left_timeout = FALSE;
      self->pointer_in_notification = FALSE;
      update_notification_timeout (self, 0);
      update_state (self);
    }
}

static void
on_banner_hover_changed (ShellMessageTray *self)
{
  gboolean hover = st_widget_get_hover (ST_WIDGET (self->banner_bin));

  if (hover == self->notification_hovered)
    return;

  self->notification_hovered = hover;
  if (hover)
    {
      reset_left_timeout (self);

      if (self->show_mouse_x >= 0)
        {
          ClutterActor *at_show =
            clutter_stage_get_actor_at_pos (get_stage (), CLUTTER_PICK_ALL,
                                            self->show_mouse_x, self->show_mouse_y);

          self->show_mouse_x = -1;
          self->show_mouse_y = -1;
          /* A banner that popped up under the pointer isn't expanded until
           * the pointer leaves and comes back, and then gets more time. */
          if (at_show && clutter_actor_contains (self->banner_bin, at_show))
            {
              self->use_longer_left_timeout = TRUE;
              return;
            }
        }

      self->pointer_in_notification = TRUE;
      update_state (self);
    }
  else
    {
      int x, y;

      /* Wait a little before hiding in case the pointer comes right back;
       * longer if the banner popped up under the pointer. */
      get_pointer (&x, &y);
      self->left_mouse_x = x;
      self->left_mouse_y = y;
      self->left_timeout_id =
        g_timeout_add_once (self->use_longer_left_timeout ? LONGER_HIDE_TIMEOUT : HIDE_TIMEOUT,
                            on_left_timeout, self);
      g_source_set_name_by_id (self->left_timeout_id, "[nitronic-shell] notification left");
    }
}

static void
on_show_done (ClutterActor *bin, gboolean finished, gpointer data)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (clutter_actor_get_parent (bin));

  if (!finished || GPOINTER_TO_UINT (data) != self->ease_serial)
    return;

  self->state = SHELL_MESSAGE_TRAY_STATE_SHOWN;
  if (!is_critical (self->notification))
    update_notification_timeout (self, NOTIFICATION_TIMEOUT);
  update_state (self);
}

static void
update_showing_notification (ShellMessageTray *self)
{
  ShellNotificationPolicy *policy;

  shell_notification_set_acknowledged (self->notification, TRUE);
  shell_notification_play_sound (self->notification);

  /* Critical banners, and those of apps set to it, show expanded. */
  policy = shell_notification_source_get_policy (shell_notification_get_source (self->notification));
  if (is_critical (self->notification) ||
      (policy && shell_notification_policy_get_force_expanded (policy)))
    expand_banner (self, TRUE);

  /* Bring the banner (back) to full opacity and position; this also covers
   * a banner that was updated while it was hiding. */
  self->state = SHELL_MESSAGE_TRAY_STATE_SHOWING;
  self->ease_serial++;
  clutter_actor_remove_all_transitions (self->banner_bin);
  shell_ease_opacity (self->banner_bin, 255, ANIMATION_TIME,
                      CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  clutter_actor_set_pivot_point (self->banner_bin, 0.5, 0.5);
  clutter_actor_set_scale (self->banner_bin, 0.9, 0.9);
  shell_ease_float (self->banner_bin, "scale-x", 1, ANIMATION_TIME,
                    CLUTTER_EASE_OUT_BACK, NULL, NULL);
  shell_ease_float (self->banner_bin, "scale-y", 1, ANIMATION_TIME,
                    CLUTTER_EASE_OUT_BACK, NULL, NULL);
  shell_ease_float (self->banner_bin, "y", 0, ANIMATION_TIME,
                    CLUTTER_EASE_OUT_BACK, on_show_done,
                    GUINT_TO_POINTER (self->ease_serial));
}

static void
on_idle_monitor_active (MetaIdleMonitor *monitor,
                        guint            watch_id,
                        gpointer         data)
{
  ShellMessageTray *self = data;

  self->user_active_while_shown = TRUE;
  update_notification_timeout (self, 2000);
  update_state (self);
}

static void
show_notification (ShellMessageTray *self)
{
  float height;
  int x, y;

  self->notification = self->queue->data;
  self->queue = g_list_delete_link (self->queue, self->queue);
  queue_changed (self);

  self->user_active_while_shown =
    meta_idle_monitor_get_idletime (self->idle_monitor) <= IDLE_TIME;
  if (!self->user_active_while_shown)
    meta_idle_monitor_add_user_active_watch (self->idle_monitor, on_idle_monitor_active,
                                             g_object_ref (self), g_object_unref);

  self->banner = shell_notification_message_new (self->notification);
  st_widget_set_can_focus (ST_WIDGET (self->banner), FALSE);
  clutter_actor_hide (CLUTTER_ACTOR (shell_message_get_expand_button (SHELL_MESSAGE (self->banner))));
  st_widget_add_style_class_name (ST_WIDGET (self->banner), "notification-banner");
  shell_blur_manager_add (shell_blur_manager_get_default (),
                          CLUTTER_ACTOR (self->banner), SHELL_BLUR_TARGET_NOTIFICATION);

  clutter_actor_add_child (self->banner_bin, CLUTTER_ACTOR (self->banner));

  clutter_actor_set_opacity (self->banner_bin, 0);
  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->banner), -1, NULL, &height);
  clutter_actor_set_y (self->banner_bin, -height);
  clutter_actor_show (CLUTTER_ACTOR (self));

  meta_compositor_disable_unredirect (get_compositor ());
  update_showing_notification (self);

  /* Where the pointer was when the banner appeared: a banner popping up
   * under the pointer isn't expanded, and the timeout is extended while the
   * pointer moves towards the banner. */
  get_pointer (&x, &y);
  self->show_mouse_x = self->last_seen_mouse_x = x;
  self->show_mouse_y = self->last_seen_mouse_y = y;

  reset_left_timeout (self);
}

static void
hide_notification_completed (ShellMessageTray *self)
{
  g_autoptr (ShellNotification) notification = g_steal_pointer (&self->notification);
  gboolean is_transient = FALSE;

  g_object_get (notification, "is-transient", &is_transient, NULL);
  if (!self->notification_removed && is_transient)
    shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_EXPIRED);

  self->pointer_in_notification = FALSE;
  self->notification_removed = FALSE;
  meta_compositor_enable_unredirect (get_compositor ());

  clutter_actor_destroy (CLUTTER_ACTOR (g_steal_pointer (&self->banner)));
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

static void
on_hide_done (ClutterActor *bin, gboolean finished, gpointer data)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (clutter_actor_get_parent (bin));

  if (GPOINTER_TO_UINT (data) != self->ease_serial)
    return;

  self->state = SHELL_MESSAGE_TRAY_STATE_HIDDEN;
  hide_notification_completed (self);
  update_state (self);
}

static void
hide_notification (ShellMessageTray *self, gboolean animate)
{
  guint duration = animate ? ANIMATION_TIME : 0;

  ungrab_focus (self);
  reset_left_timeout (self);

  self->state = SHELL_MESSAGE_TRAY_STATE_HIDING;
  self->ease_serial++;
  clutter_actor_remove_all_transitions (self->banner_bin);
  shell_ease_opacity (self->banner_bin, 0, duration, CLUTTER_EASE_OUT_BACK, NULL, NULL);
  shell_ease_float (self->banner_bin, "y", -clutter_actor_get_height (self->banner_bin),
                    duration, CLUTTER_EASE_OUT_BACK, on_hide_done,
                    GUINT_TO_POINTER (self->ease_serial));
}

static gboolean
has_primary_monitor (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  return meta_display_get_n_monitors (display) > 0 &&
         meta_display_get_primary_monitor (display) >= 0;
}

static gboolean
has_notifications (ShellMessageTray *self)
{
  gboolean value = FALSE;

  g_object_get (self->session_mode, "has-notifications", &value, NULL);
  return value;
}

/* All the decisions happen here; the event handlers only update the state
 * fields above. */
static void
update_state (ShellMessageTray *self)
{
  gboolean has_monitor = has_primary_monitor ();
  gboolean changed = FALSE;
  gboolean notifications;

  shell_actor_set_visible (CLUTTER_ACTOR (self),
                           !self->banner_blocked && has_monitor && self->banner != NULL);
  if (self->banner_blocked || !has_monitor)
    return;

  /* State changes call back in here; run again once this pass is done. */
  if (self->updating_state)
    {
      self->update_pending = TRUE;
      return;
    }
  self->updating_state = TRUE;

again:
  self->update_pending = FALSE;

  for (GList *l = self->queue; l;)
    {
      GList *next = l->next;

      if (shell_notification_get_acknowledged (l->data))
        {
          g_object_unref (l->data);
          self->queue = g_list_delete_link (self->queue, l);
          changed = TRUE;
        }
      l = next;
    }
  if (changed)
    queue_changed (self);

  notifications = has_notifications (self);

  if (self->state == SHELL_MESSAGE_TRAY_STATE_HIDDEN)
    {
      ShellNotification *next = self->queue ? self->queue->data : NULL;

      if (notifications && next)
        {
          MetaDisplay *display = shell_global_get_display (shell_global_get ());
          gboolean limited, for_feedback = FALSE;

          g_object_get (next, "for-feedback", &for_feedback, NULL);
          limited = self->busy ||
                    meta_display_get_monitor_in_fullscreen (display,
                                                            meta_display_get_primary_monitor (display));
          if (!limited || for_feedback || is_critical (next))
            show_notification (self);
        }
    }
  else if (self->state == SHELL_MESSAGE_TRAY_STATE_SHOWING ||
           self->state == SHELL_MESSAGE_TRAY_STATE_SHOWN)
    {
      gboolean expired =
        (self->user_active_while_shown &&
         self->state == SHELL_MESSAGE_TRAY_STATE_SHOWN &&
         self->notification_timeout_id == 0 &&
         !is_critical (self->notification) &&
         !self->pointer_in_notification) ||
        self->notification_expired;

      if (self->notification_removed || !notifications || expired)
        {
          hide_notification (self, notifications && !self->notification_removed);
        }
      else if (self->state == SHELL_MESSAGE_TRAY_STATE_SHOWN && self->pointer_in_notification)
        {
          if (!shell_message_get_expanded (SHELL_MESSAGE (self->banner)))
            expand_banner (self, FALSE);
          else
            grab_focus (self);
        }
    }

  self->notification_expired = FALSE;
  if (self->update_pending)
    goto again;

  self->updating_state = FALSE;
}

static gint
compare_urgency (gconstpointer a, gconstpointer b)
{
  return (int) shell_notification_get_urgency ((ShellNotification *) b) -
         (int) shell_notification_get_urgency ((ShellNotification *) a);
}

static void
on_request_banner (ShellMessageTray        *self,
                   ShellNotification       *notification,
                   ShellNotificationSource *source)
{
  ShellNotificationPolicy *policy;
  ShellNotificationUrgency urgency = shell_notification_get_urgency (notification);

  /* Acknowledged notifications never get a banner. */
  if (shell_notification_get_acknowledged (notification))
    return;
  if (urgency == SHELL_NOTIFICATION_URGENCY_LOW)
    return;

  policy = shell_notification_source_get_policy (shell_notification_get_source (notification));
  if (policy && !shell_notification_policy_get_show_banners (policy) &&
      urgency != SHELL_NOTIFICATION_URGENCY_CRITICAL)
    return;

  if (self->notification == notification)
    {
      /* Updating the banner being shown extends its time, and brings back
       * one that was hiding. */
      update_showing_notification (self);
    }
  else if (!g_list_find (self->queue, notification))
    {
      /* With a full queue, only the panel indicator shows it; critical
       * notifications still queue, as only banners can expand. */
      guint count = g_list_length (self->queue) + (self->notification ? 1 : 0);

      if (count < MAX_NOTIFICATIONS_IN_QUEUE || urgency == SHELL_NOTIFICATION_URGENCY_CRITICAL)
        {
          /* Last among equals, as GNOME's push and stable sort: a burst of
           * banners shows oldest first (g_list_insert_sorted puts a new item
           * before its equals; g_list_sort is stable) */
          self->queue = g_list_append (self->queue, g_object_ref (notification));
          self->queue = g_list_sort (self->queue, compare_urgency);
          queue_changed (self);
        }
    }

  update_state (self);
}

static void
on_notification_removed (ShellMessageTray        *self,
                         ShellNotification       *notification,
                         ShellNotificationSource *source)
{
  GList *l;

  if (self->notification == notification)
    {
      self->notification_removed = TRUE;
      if (self->state == SHELL_MESSAGE_TRAY_STATE_SHOWN ||
          self->state == SHELL_MESSAGE_TRAY_STATE_SHOWING)
        {
          self->pointer_in_notification = FALSE;
          update_notification_timeout (self, 0);
          update_state (self);
        }
    }
  else if ((l = g_list_find (self->queue, notification)))
    {
      g_object_unref (l->data);
      self->queue = g_list_delete_link (self->queue, l);
      queue_changed (self);
    }
}

static void
on_source_added (ShellMessageTray *self, ShellNotificationSource *source)
{
  g_signal_connect_object (source, "notification-request-banner",
                           G_CALLBACK (on_request_banner), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (source, "notification-removed",
                           G_CALLBACK (on_notification_removed), self, G_CONNECT_SWAPPED);
  g_signal_emit (self, signals[SOURCE_ADDED], 0, source);
}

static void
on_source_removed (ShellMessageTray *self, ShellNotificationSource *source)
{
  g_signal_handlers_disconnect_by_data (source, self);
  g_signal_emit (self, signals[SOURCE_REMOVED], 0, source);
}

static void
on_presence_status (ShellMessageTray *self, guint status)
{
  if (status == PRESENCE_BUSY)
    {
      /* Hide the banner now. */
      update_notification_timeout (self, 0);
      self->busy = TRUE;
    }
  else if (status != PRESENCE_IDLE)
    {
      /* Keep busy through IDLE, so banners queued while busy don't show as
       * the screen saver comes on. */
      self->busy = FALSE;
    }

  update_state (self);
}

static void
on_presence_signal (GDBusProxy *proxy,
                    const char *sender,
                    const char *signal_name,
                    GVariant   *parameters,
                    gpointer    data)
{
  guint status;

  if (g_strcmp0 (signal_name, "StatusChanged") != 0 ||
      !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(u)")))
    return;

  g_variant_get (parameters, "(u)", &status);
  on_presence_status (data, status);
}

static void
on_presence_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) status = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  ShellMessageTray *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Failed to connect to the session presence: %s", error->message);
      return;
    }

  self = data;
  self->presence = proxy;
  g_signal_connect (proxy, "g-signal", G_CALLBACK (on_presence_signal), self);

  status = g_dbus_proxy_get_cached_property (proxy, "status");
  if (status && g_variant_is_of_type (status, G_VARIANT_TYPE_UINT32))
    on_presence_status (self, g_variant_get_uint32 (status));
}

static gboolean
on_escape (GObject             *object,
           const char          *action_name,
           guint                key_val,
           ClutterModifierType  modifiers,
           gpointer             data)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (object);

  self->notification_expired = TRUE;
  update_state (self);
  return CLUTTER_EVENT_STOP;
}

static void
on_focus_active_notification (MetaDisplay        *display,
                              MetaWindow         *window,
                              const ClutterEvent *event,
                              MetaKeyBinding     *binding,
                              gpointer            data)
{
  ShellMessageTray *self = data;

  if (self->banner)
    expand_banner (self, FALSE);
}

static void
shell_message_tray_constructed (GObject *object)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (object);
  ShellGlobal *global = shell_global_get ();
  ShellWM *wm = shell_global_get_window_manager (global);
  g_autoptr (GSettings) keybindings = g_settings_new (SHELL_KEYBINDINGS_SCHEMA);
  GList *sources;

  G_OBJECT_CLASS (shell_message_tray_parent_class)->constructed (object);

  self->idle_monitor = meta_backend_get_core_idle_monitor (shell_global_get_backend (global));

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            "org.gnome.SessionManager",
                            "/org/gnome/SessionManager/Presence",
                            "org.gnome.SessionManager.Presence",
                            self->cancellable, on_presence_ready, self);

  g_signal_connect_object (shell_global_get_display (global), "in-fullscreen-changed",
                           G_CALLBACK (update_state), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->session_mode, "updated",
                           G_CALLBACK (update_state), self, G_CONNECT_SWAPPED);

  if (wm)
    shell_wm_add_keybinding (wm, "focus-active-notification", keybindings,
                             META_KEY_BINDING_NONE,
                             SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW,
                             on_focus_active_notification, self, NULL);

  g_signal_connect_object (self->manager, "source-added",
                           G_CALLBACK (on_source_added), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->manager, "source-removed",
                           G_CALLBACK (on_source_removed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->manager, "policy-changed",
                           G_CALLBACK (update_state), self, G_CONNECT_SWAPPED);
  sources = shell_notification_manager_get_sources (self->manager);
  for (GList *l = sources; l; l = l->next)
    on_source_added (self, l->data);
  g_list_free (sources);

  update_state (self);
}

static void
shell_message_tray_dispose (GObject *object)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_handle_id (&self->notification_timeout_id, g_source_remove);
  g_clear_handle_id (&self->left_timeout_id, g_source_remove);
  focus_ungrabbed (self);
  g_clear_object (&self->presence);
  g_list_free_full (g_steal_pointer (&self->queue), g_object_unref);
  g_clear_object (&self->notification);

  G_OBJECT_CLASS (shell_message_tray_parent_class)->dispose (object);
}

static void
shell_message_tray_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (object);

  switch (prop_id)
    {
    case PROP_QUEUE_COUNT:
      g_value_set_int (value, shell_message_tray_get_queue_count (self));
      break;
    case PROP_BANNER_ALIGNMENT:
      g_value_set_enum (value, shell_message_tray_get_banner_alignment (self));
      break;
    case PROP_BANNER_BLOCKED:
      g_value_set_boolean (value, self->banner_blocked);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_tray_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  ShellMessageTray *self = SHELL_MESSAGE_TRAY (object);

  switch (prop_id)
    {
    case PROP_BANNER_ALIGNMENT:
      shell_message_tray_set_banner_alignment (self, g_value_get_enum (value));
      break;
    case PROP_BANNER_BLOCKED:
      shell_message_tray_set_banner_blocked (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_tray_class_init (ShellMessageTrayClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->constructed = shell_message_tray_constructed;
  object_class->dispose = shell_message_tray_dispose;
  object_class->get_property = shell_message_tray_get_property;
  object_class->set_property = shell_message_tray_set_property;

  props[PROP_QUEUE_COUNT] =
    g_param_spec_int ("queue-count", NULL, NULL, 0, G_MAXINT, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_BANNER_ALIGNMENT] =
    g_param_spec_enum ("banner-alignment", NULL, NULL,
                       CLUTTER_TYPE_ACTOR_ALIGN, CLUTTER_ACTOR_ALIGN_CENTER,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_BANNER_BLOCKED] =
    g_param_spec_boolean ("banner-blocked", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[QUEUE_CHANGED] =
    g_signal_new ("queue-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SOURCE_ADDED] =
    g_signal_new ("source-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_SOURCE);
  signals[SOURCE_REMOVED] =
    g_signal_new ("source-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_SOURCE);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "close", CLUTTER_KEY_Escape, CLUTTER_RELEASE_MASK,
                                       G_CALLBACK (on_escape), NULL, NULL);
}

static void
shell_message_tray_init (ShellMessageTray *self)
{
  self->manager = shell_notification_manager_get_default ();
  self->session_mode = shell_session_mode_get_default ();
  self->cancellable = g_cancellable_new ();
  self->left_mouse_x = self->left_mouse_y = -1;
  self->show_mouse_x = self->show_mouse_y = -1;

  self->banner_bin = g_object_new (ST_TYPE_WIDGET,
                                   "name", "notification-container",
                                   "reactive", TRUE,
                                   "track-hover", TRUE,
                                   "y-align", CLUTTER_ACTOR_ALIGN_START,
                                   "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                   "y-expand", TRUE,
                                   "x-expand", TRUE,
                                   "layout-manager", clutter_bin_layout_new (),
                                   NULL);
  g_signal_connect_swapped (self->banner_bin, "notify::hover",
                            G_CALLBACK (on_banner_hover_changed), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->banner_bin);
}

/**
 * shell_message_tray_new:
 * @panel_box: the panel's box; banners stay clear of it while it's shown
 *
 * Returns: (transfer floating): the banner tray of the primary monitor
 */
ShellMessageTray *
shell_message_tray_new (ClutterActor *panel_box)
{
  ShellMessageTray *self = g_object_new (SHELL_TYPE_MESSAGE_TRAY,
                                         "visible", FALSE,
                                         "clip-to-allocation", TRUE,
                                         "layout-manager", clutter_bin_layout_new (),
                                         NULL);
  ClutterConstraint *constraint = shell_monitor_constraint_new ();

  g_object_set (constraint, "primary", TRUE, NULL);
  if (panel_box)
    g_object_bind_property (panel_box, "visible", constraint, "work-area", G_BINDING_SYNC_CREATE);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self), constraint);

  return self;
}

/**
 * shell_message_tray_get_banner_bin:
 *
 * Returns: (transfer none): the actor holding the banner, for input regions
 */
ClutterActor *
shell_message_tray_get_banner_bin (ShellMessageTray *self)
{
  return self->banner_bin;
}

void
shell_message_tray_add (ShellMessageTray        *self,
                        ShellNotificationSource *source)
{
  shell_notification_manager_add (self->manager, source);
}

gboolean
shell_message_tray_contains (ShellMessageTray        *self,
                             ShellNotificationSource *source)
{
  return shell_notification_manager_contains (self->manager, source);
}

/**
 * shell_message_tray_get_sources:
 *
 * Returns: (transfer container) (element-type ShellNotificationSource): the sources
 */
GList *
shell_message_tray_get_sources (ShellMessageTray *self)
{
  return shell_notification_manager_get_sources (self->manager);
}

int
shell_message_tray_get_queue_count (ShellMessageTray *self)
{
  return g_list_length (self->queue);
}

/**
 * shell_message_tray_peek_queue: (skip)
 *
 * Returns: (transfer none) (element-type ShellNotification): the
 *   notifications waiting for a banner, in the order they will show
 */
GList *
shell_message_tray_peek_queue (ShellMessageTray *self)
{
  return self->queue;
}

ClutterActorAlign
shell_message_tray_get_banner_alignment (ShellMessageTray *self)
{
  return clutter_actor_get_x_align (self->banner_bin);
}

void
shell_message_tray_set_banner_alignment (ShellMessageTray *self,
                                         ClutterActorAlign align)
{
  if (clutter_actor_get_x_align (self->banner_bin) == align)
    return;

  clutter_actor_set_x_align (self->banner_bin, align);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_BANNER_ALIGNMENT]);
}

gboolean
shell_message_tray_get_banner_blocked (ShellMessageTray *self)
{
  return self->banner_blocked;
}

void
shell_message_tray_set_banner_blocked (ShellMessageTray *self,
                                       gboolean          blocked)
{
  if (self->banner_blocked == blocked)
    return;

  self->banner_blocked = blocked;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_BANNER_BLOCKED]);
  update_state (self);
}

/**
 * shell_message_tray_set_drag_active:
 * @active: whether a window, item or Xdnd drag is going on
 *
 * Banners don't take pointer input during drags, so they don't get in the
 * way of drop targets.
 */
void
shell_message_tray_set_drag_active (ShellMessageTray *self,
                                    gboolean          active)
{
  shell_util_set_hidden_from_pick (CLUTTER_ACTOR (self), active);
}
