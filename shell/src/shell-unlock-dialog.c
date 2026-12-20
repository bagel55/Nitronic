/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellUnlockDialog: the lock screen. A clock with a hint that crossfades
 * with the authentication prompt (by click, key, scroll or swipe), the
 * notifications and media players allowed on the lock screen, the
 * blurred backgrounds, and the "Switch User" and login options buttons.
 * Replaces js/ui/unlockDialog.js.
 */

#include "config.h"

#define GNOME_DESKTOP_USE_UNSTABLE_API

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <act/act.h>
#include <gdm/gdm-user-switching.h>
#include <meta/meta-backend.h>
#include <meta/meta-idle-monitor.h>
#include <meta/meta-monitor-manager.h>

#include "shell-auth-prompt.h"
#include "shell-background.h"
#include "shell-blur-effect.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-lock-dialogs.h"
#include "shell-message.h"
#include "shell-monitor-constraint.h"
#include "shell-mpris.h"
#include "shell-notification.h"
#include "shell-swipe-tracker.h"
#include "shell-switcher-popup.h"
#include "shell-util.h"
#include "shell-schemas.h"
#include "shell-wall-clock.h"

#define PRIMARY_UNLOCK_METHOD_SECTION_NAME _("Unlock Options")

/* Back to the clock after this long idle (seconds) */
#define IDLE_TIMEOUT (2 * 60)
/* The unlock hint shows after this long (seconds) */
#define HINT_TIMEOUT 4

#define CROSSFADE_TIME 300
#define FADE_OUT_TRANSLATION 200
#define FADE_OUT_SCALE 0.3

#define BLUR_BRIGHTNESS 0.65
#define BLUR_RADIUS 90

#define AUTH_PROMPT_VERTICAL_CENTER_OFFSET 50

/* Notifications on the lock screen */

#define SHELL_TYPE_LOCK_NOTIFICATIONS (shell_lock_notifications_get_type ())
G_DECLARE_FINAL_TYPE (ShellLockNotifications, shell_lock_notifications,
                      SHELL, LOCK_NOTIFICATIONS, StBoxLayout)

typedef struct
{
  ShellLockNotifications *box;
  ShellNotificationSource *source;
  gboolean visible;
  gboolean detailed;
  gboolean has_critical;
  ClutterActor *source_box;
  ClutterActor *title_label;
  ClutterActor *count_label;
} SourceEntry;

struct _ShellLockNotifications
{
  StBoxLayout parent_instance;
  ClutterActor *notification_box;
  StScrollView *scroll_view;
  ShellMprisSource *media_source;
  GHashTable *players;   /* player -> message */
  GHashTable *sources;   /* source -> SourceEntry */
  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellLockNotifications, shell_lock_notifications, ST_TYPE_BOX_LAYOUT)

enum { NOTIFICATIONS_WAKE_UP_SCREEN, N_NOTIFICATIONS_SIGNALS };
static guint notifications_signals[N_NOTIFICATIONS_SIGNALS];

static void
notifications_update_visibility (ShellLockNotifications *self)
{
  gboolean any = FALSE;

  for (ClutterActor *c = clutter_actor_get_first_child (self->notification_box); c;
       c = clutter_actor_get_next_sibling (c))
    any |= clutter_actor_is_visible (c);

  shell_actor_set_visible (self->notification_box, any);
  shell_actor_set_visible (CLUTTER_ACTOR (self), any);
}

static char *
single_line (const char *text)
{
  g_autofree char *copy = g_strdup (text ? text : "");

  g_strdelimit (copy, "\n", ' ');
  return g_steal_pointer (&copy);
}

static gboolean
title_without_newlines (GBinding     *binding,
                        const GValue *from,
                        GValue       *to,
                        gpointer      data)
{
  g_value_take_string (to, single_line (g_value_get_string (from)));
  return TRUE;
}

static ClutterActor *
source_icon (ShellNotificationSource *source)
{
  ClutterActor *icon = g_object_new (ST_TYPE_ICON, "style-class", "unlock-dialog-notification-icon",
                                     "fallback-icon-name", "application-x-executable", NULL);

  g_object_bind_property (source, "icon", icon, "gicon", G_BINDING_SYNC_CREATE);
  return icon;
}

static void
make_source (SourceEntry *e)
{
  ShellNotificationSource *source = e->source;
  ClutterActor *text_box;
  int count = shell_notification_source_get_unseen_count (source);
  g_autofree char *count_text = g_strdup_printf ("%d", count);

  clutter_actor_add_child (e->source_box, source_icon (source));

  text_box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, "y-expand", TRUE,
                           "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (e->source_box, text_box);

  e->title_label = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-notification-label",
                                 "x-expand", TRUE, "x-align", CLUTTER_ACTOR_ALIGN_START, NULL);
  g_object_bind_property (source, "title", e->title_label, "text", G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (text_box, e->title_label);

  e->count_label = g_object_new (ST_TYPE_LABEL, "text", count_text, "visible", count > 1,
                                 "style-class", "unlock-dialog-notification-count-text", NULL);
  clutter_actor_add_child (text_box, e->count_label);

  shell_actor_set_visible (e->source_box, count != 0);
}

static void
make_detailed_source (SourceEntry *e)
{
  ShellNotificationSource *source = e->source;
  ClutterActor *text_box;
  g_autoptr (GList) notifications = NULL;
  gboolean visible = FALSE;

  clutter_actor_add_child (e->source_box, source_icon (source));

  text_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_add_child (e->source_box, text_box);

  e->title_label = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-notification-label", NULL);
  g_object_bind_property_full (source, "title", e->title_label, "text", G_BINDING_SYNC_CREATE,
                               title_without_newlines, NULL, NULL, NULL);
  clutter_actor_add_child (text_box, e->title_label);

  notifications = shell_notification_source_get_notifications (source);
  for (GList *l = notifications; l; l = l->next)
    {
      ShellNotification *n = l->data;
      g_autofree char *body = NULL;
      g_autofree char *title = NULL;
      g_autofree char *markup = NULL;
      gboolean use_markup = FALSE;
      ClutterActor *label;

      if (shell_notification_get_acknowledged (n))
        continue;

      g_object_get (n, "use-body-markup", &use_markup, NULL);
      if (shell_notification_get_body (n) && *shell_notification_get_body (n))
        {
          g_autofree char *line = single_line (shell_notification_get_body (n));
          body = shell_util_fix_markup (line, use_markup);
        }
      title = shell_util_fix_markup (shell_notification_get_title (n), FALSE);
      markup = g_strdup_printf ("<b>%s</b> %s", title ? title : "", body ? body : "");

      label = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-notification-count-text", NULL);
      clutter_text_set_markup (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (label))), markup);
      clutter_actor_add_child (text_box, label);
      visible = TRUE;
    }

  e->count_label = NULL;
  shell_actor_set_visible (e->source_box, visible);
}

static gboolean
should_show_details (ShellNotificationSource *source)
{
  return shell_notification_policy_get_details_in_lock_screen (shell_notification_source_get_policy (source)) ||
         shell_notification_source_get_narrowest_privacy_scope (source) == SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM;
}

static void
update_source_box_style (SourceEntry *e)
{
  g_autoptr (GList) notifications = shell_notification_source_get_notifications (e->source);
  gboolean critical = FALSE;

  for (GList *l = notifications; l; l = l->next)
    critical |= shell_notification_get_urgency (l->data) == SHELL_NOTIFICATION_URGENCY_CRITICAL;

  if (critical == e->has_critical)
    return;
  e->has_critical = critical;
  if (critical)
    st_widget_add_style_class_name (ST_WIDGET (e->source_box), "critical");
  else
    st_widget_remove_style_class_name (ST_WIDGET (e->source_box), "critical");
}

static void
show_source (SourceEntry *e)
{
  if (e->detailed)
    make_detailed_source (e);
  else
    make_source (e);

  shell_actor_set_visible (e->source_box,
                           e->visible && shell_notification_source_get_unseen_count (e->source) > 0);
  update_source_box_style (e);
}

static void
rebuild_source (SourceEntry *e)
{
  clutter_actor_destroy_all_children (e->source_box);
  e->title_label = e->count_label = NULL;
  show_source (e);
}

static void
wake_up_screen_for_source (SourceEntry *e)
{
  if (!g_settings_get_boolean (e->box->settings, "show-banners"))
    return;
  if (clutter_actor_is_visible (e->source_box))
    g_signal_emit (e->box, notifications_signals[NOTIFICATIONS_WAKE_UP_SCREEN], 0);
}

static void
on_source_count (SourceEntry *e)
{
  /* A change in the count may change whether details are shown */
  gboolean old_detailed = e->detailed;
  int count;

  e->detailed = should_show_details (e->source);

  if (e->detailed || old_detailed != e->detailed)
    {
      /* A notification came or went: build the list again */
      rebuild_source (e);
    }
  else if (e->count_label)
    {
      g_autofree char *text = NULL;

      count = shell_notification_source_get_unseen_count (e->source);
      text = g_strdup_printf ("%d", count);
      st_label_set_text (ST_LABEL (e->count_label), text);
      shell_actor_set_visible (e->count_label, count > 1);
    }

  shell_actor_set_visible (e->source_box,
                           e->visible && shell_notification_source_get_unseen_count (e->source) > 0);
  notifications_update_visibility (e->box);
  wake_up_screen_for_source (e);
}

static void
on_source_title (SourceEntry *e)
{
  if (e->title_label && !e->detailed)
    st_label_set_text (ST_LABEL (e->title_label),
                       shell_message_source_get_title (SHELL_MESSAGE_SOURCE (e->source)));
}

static void
on_policy_changed (ShellNotificationPolicy *policy,
                   GParamSpec              *pspec,
                   SourceEntry             *e)
{
  if (g_str_equal (pspec->name, "show-in-lock-screen"))
    {
      gboolean visible = shell_notification_policy_get_show_in_lock_screen (policy);

      if (e->visible == visible)
        return;
      e->visible = visible;
      shell_actor_set_visible (e->source_box,
                               visible && shell_notification_source_get_unseen_count (e->source) > 0);
      notifications_update_visibility (e->box);
      wake_up_screen_for_source (e);
    }
  else
    {
      gboolean detailed = should_show_details (e->source);

      if (e->detailed == detailed)
        return;
      e->detailed = detailed;
      rebuild_source (e);
    }
}

static void
source_entry_free (SourceEntry *e)
{
  g_signal_handlers_disconnect_by_data (e->source, e);
  g_signal_handlers_disconnect_by_data (shell_notification_source_get_policy (e->source), e);
  if (e->source_box)
    clutter_actor_destroy (e->source_box);
  g_object_unref (e->source);
  g_free (e);
}

static void
on_source_destroy (ShellNotificationSource *source,
                   int                      reason,
                   SourceEntry             *e)
{
  ShellLockNotifications *self = e->box;

  g_hash_table_remove (self->sources, source);
  notifications_update_visibility (self);
}

static void
on_new_source_shown (ClutterActor *widget,
                     gboolean      finished,
                     gpointer      data)
{
  ShellLockNotifications *self = data;

  if (!finished)   /* GNOME's onComplete: only a finished fade */
    return;

  g_object_set (self->scroll_view, "vscrollbar-policy", ST_POLICY_AUTOMATIC, NULL);
  clutter_actor_set_height (widget, -1);
}

static void
add_source (ShellLockNotifications  *self,
            ShellNotificationSource *source,
            gboolean                 initial)
{
  SourceEntry *e = g_new0 (SourceEntry, 1);

  e->box = self;
  e->source = g_object_ref (source);
  e->visible = shell_notification_policy_get_show_in_lock_screen (shell_notification_source_get_policy (source));
  e->detailed = should_show_details (source);
  e->source_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "unlock-dialog-notification-source",
                                "x-expand", TRUE, NULL);
  show_source (e);
  clutter_actor_insert_child_at_index (self->notification_box, e->source_box,
                                       g_hash_table_size (self->players));

  g_signal_connect_swapped (source, "notify::count", G_CALLBACK (on_source_count), e);
  g_signal_connect_swapped (source, "notify::title", G_CALLBACK (on_source_title), e);
  g_signal_connect (source, "destroy", G_CALLBACK (on_source_destroy), e);
  g_signal_connect (shell_notification_source_get_policy (source), "notify",
                    G_CALLBACK (on_policy_changed), e);

  g_hash_table_insert (self->sources, source, e);

  if (!initial)
    {
      float nat_height;

      /* No scrollbars while animating, if they aren't needed now */
      if (clutter_actor_get_height (CLUTTER_ACTOR (self->scroll_view)) >=
          clutter_actor_get_height (self->notification_box))
        g_object_set (self->scroll_view, "vscrollbar-policy", ST_POLICY_NEVER, NULL);

      clutter_actor_get_preferred_height (e->source_box, -1, NULL, &nat_height);
      clutter_actor_set_height (e->source_box, 0);
      shell_ease_float (e->source_box, "height", nat_height, 250, CLUTTER_EASE_OUT_QUAD,
                        on_new_source_shown, self);

      notifications_update_visibility (self);
      wake_up_screen_for_source (e);
    }
}

static void
on_source_added (ShellNotificationManager *manager,
                 ShellNotificationSource  *source,
                 ShellLockNotifications   *self)
{
  add_source (self, source, FALSE);
}

static void
add_player (ShellLockNotifications *self,
            ShellMprisPlayer       *player)
{
  ClutterActor *message = CLUTTER_ACTOR (shell_media_message_new (player));

  g_hash_table_insert (self->players, g_object_ref (player), message);
  clutter_actor_insert_child_at_index (self->notification_box, message, 0);
  notifications_update_visibility (self);
}

static void
on_player_added (ShellMprisSource       *source,
                 ShellMprisPlayer       *player,
                 ShellLockNotifications *self)
{
  add_player (self, player);
}

static void
on_player_removed (ShellMprisSource       *source,
                   ShellMprisPlayer       *player,
                   ShellLockNotifications *self)
{
  ClutterActor *message = g_hash_table_lookup (self->players, player);

  if (!message)
    return;
  clutter_actor_destroy (message);
  g_hash_table_remove (self->players, player);
  notifications_update_visibility (self);
}

static void
shell_lock_notifications_dispose (GObject *object)
{
  ShellLockNotifications *self = SHELL_LOCK_NOTIFICATIONS (object);

  g_signal_handlers_disconnect_by_func (shell_notification_manager_get_default (), on_source_added, self);
  g_clear_pointer (&self->sources, g_hash_table_unref);
  if (self->media_source)
    g_signal_handlers_disconnect_by_data (self->media_source, self);
  g_clear_object (&self->media_source);
  g_clear_pointer (&self->players, g_hash_table_unref);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_lock_notifications_parent_class)->dispose (object);
}

static void
shell_lock_notifications_class_init (ShellLockNotificationsClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_lock_notifications_dispose;

  notifications_signals[NOTIFICATIONS_WAKE_UP_SCREEN] =
    g_signal_new ("wake-up-screen", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_lock_notifications_init (ShellLockNotifications *self)
{
}

static ShellLockNotifications *
lock_notifications_new (void)
{
  ShellLockNotifications *self = g_object_new (SHELL_TYPE_LOCK_NOTIFICATIONS,
                                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                               "name", "unlockDialogNotifications", NULL);
  ShellNotificationManager *manager = shell_notification_manager_get_default ();
  g_autoptr (GList) players = NULL;
  g_autoptr (GList) sources = NULL;

  self->notification_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                         "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                         "style-class", "unlock-dialog-notifications-container",
                                         NULL);
  self->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW, "child", self->notification_box, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->scroll_view));

  self->players = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  self->media_source = shell_mpris_source_new ();
  g_signal_connect (self->media_source, "player-added", G_CALLBACK (on_player_added), self);
  g_signal_connect (self->media_source, "player-removed", G_CALLBACK (on_player_removed), self);
  players = shell_mpris_source_get_players (self->media_source);
  for (GList *l = players; l; l = l->next)
    add_player (self, l->data);

  self->settings = g_settings_new (NOTIFICATIONS_SCHEMA);

  self->sources = g_hash_table_new_full (NULL, NULL, NULL, (GDestroyNotify) source_entry_free);
  sources = shell_notification_manager_get_sources (manager);
  for (GList *l = sources; l; l = l->next)
    add_source (self, l->data, TRUE);
  notifications_update_visibility (self);

  g_signal_connect (manager, "source-added", G_CALLBACK (on_source_added), self);
  return self;
}

/* The clock */

#define SHELL_TYPE_LOCK_CLOCK (shell_lock_clock_get_type ())
G_DECLARE_FINAL_TYPE (ShellLockClock, shell_lock_clock, SHELL, LOCK_CLOCK, StBoxLayout)

struct _ShellLockClock
{
  StBoxLayout parent_instance;
  ClutterActor *time;
  ClutterActor *date;
  ClutterActor *hint;
  ClutterSeat *seat;
  MetaIdleMonitor *idle_monitor;
  guint idle_watch_id;
  char *auth_hint;
  int shown_day;   /* year * 1000 + day of year the date shows */
};

G_DEFINE_FINAL_TYPE (ShellLockClock, shell_lock_clock, ST_TYPE_BOX_LAYOUT)

/* While the lock screen shows the clock */
static void
clock_update (gpointer data, GDateTime *now)
{
  ShellLockClock *self = data;
  g_autofree char *time = shell_wall_clock_format (shell_wall_clock_get_default (), now, TRUE);
  g_autofree char *date = NULL;
  int day = g_date_time_get_year (now) * 1000 + g_date_time_get_day_of_year (now);

  st_label_set_text (ST_LABEL (self->time), g_strstrip (time));

  /* The date changes once a day */
  if (day == self->shown_day)
    return;
  self->shown_day = day;
  /* Translators: This is a time format for a date in long format */
  date = g_date_time_format (now, shell_util_translate_time_string (N_("%A %B %-d")));
  st_label_set_text (ST_LABEL (self->date), date);
}

static void
clock_update_hint (ShellLockClock *self)
{
  const char *text;

  if (self->auth_hint)
    text = self->auth_hint;
  else if (clutter_seat_get_touch_mode (self->seat))
    text = _("Swipe up");
  else
    text = _("Click or press a key");

  st_label_set_text (ST_LABEL (self->hint), text);
}

static void
clock_select_auth_hint (ShellLockClock *self,
                        const char     *hint)
{
  g_free (self->auth_hint);
  self->auth_hint = g_strdup (hint);
  clock_update_hint (self);
}

static void
on_hint_idle (MetaIdleMonitor *monitor,
              guint            watch_id,
              gpointer         data)
{
  ShellLockClock *self = data;

  shell_ease_opacity (self->hint, 255, CROSSFADE_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_power_save_changed (ShellLockClock *self)
{
  clutter_actor_set_opacity (self->hint, 0);
}

static void
shell_lock_clock_dispose (GObject *object)
{
  ShellLockClock *self = SHELL_LOCK_CLOCK (object);
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());

  if (self->idle_watch_id)
    meta_idle_monitor_remove_watch (self->idle_monitor, self->idle_watch_id);
  self->idle_watch_id = 0;
  if (self->seat)
    g_signal_handlers_disconnect_by_func (self->seat, clock_update_hint, self);
  self->seat = NULL;
  g_signal_handlers_disconnect_by_func (meta_backend_get_monitor_manager (backend),
                                        on_power_save_changed, self);
  g_clear_pointer (&self->auth_hint, g_free);

  G_OBJECT_CLASS (shell_lock_clock_parent_class)->dispose (object);
}

static void
shell_lock_clock_class_init (ShellLockClockClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_lock_clock_dispose;
}

static void
shell_lock_clock_init (ShellLockClock *self)
{
}

static ShellLockClock *
lock_clock_new (void)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  ShellLockClock *self = g_object_new (SHELL_TYPE_LOCK_CLOCK, "style-class", "unlock-dialog-clock",
                                       "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);

  self->time = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-clock-time",
                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  self->date = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-clock-date",
                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  self->hint = g_object_new (ST_TYPE_LABEL, "style-class", "unlock-dialog-clock-hint",
                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER, "opacity", 0, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->time);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->date);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->hint);

  shell_wall_clock_follow (shell_wall_clock_get_default (), CLUTTER_ACTOR (self), clock_update, self);

  self->seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (self))));
  g_signal_connect_swapped (self->seat, "notify::touch-mode", G_CALLBACK (clock_update_hint), self);

  g_signal_connect_swapped (meta_backend_get_monitor_manager (backend), "power-save-mode-changed",
                            G_CALLBACK (on_power_save_changed), self);

  self->idle_monitor = meta_backend_get_core_idle_monitor (backend);
  self->idle_watch_id = meta_idle_monitor_add_idle_watch (self->idle_monitor, HINT_TIMEOUT * 1000,
                                                          on_hint_idle, self, NULL);

  clock_update_hint (self);
  return self;
}

/* The clock and prompt, crossfading */

#define SHELL_TYPE_UNLOCK_STACK (shell_unlock_stack_get_type ())
G_DECLARE_FINAL_TYPE (ShellUnlockStack, shell_unlock_stack, SHELL, UNLOCK_STACK, StWidget)

struct _ShellUnlockStack
{
  StWidget parent_instance;
  ClutterActor *prompt_box;
  ClutterActor *clock;
  double progress;
};

G_DEFINE_FINAL_TYPE (ShellUnlockStack, shell_unlock_stack, ST_TYPE_WIDGET)

static void
shell_unlock_stack_get_preferred_height (ClutterActor *actor,
                                         float         for_width,
                                         float        *min,
                                         float        *nat)
{
  ShellUnlockStack *self = SHELL_UNLOCK_STACK (actor);
  float clock_min, clock_nat, prompt_min, prompt_nat;

  clutter_actor_get_preferred_height (self->clock, for_width, &clock_min, &clock_nat);
  clutter_actor_get_preferred_height (self->prompt_box, for_width, &prompt_min, &prompt_nat);

  if (min)
    *min = clock_min + (prompt_min - clock_min) * self->progress;
  if (nat)
    *nat = clock_nat + (prompt_nat - clock_nat) * self->progress;
}

static void
shell_unlock_stack_class_init (ShellUnlockStackClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->get_preferred_height = shell_unlock_stack_get_preferred_height;
}

static void
shell_unlock_stack_init (ShellUnlockStack *self)
{
}

static ShellUnlockStack *
unlock_stack_new (ClutterActor *prompt_box,
                  ClutterActor *clock)
{
  ShellUnlockStack *self = g_object_new (SHELL_TYPE_UNLOCK_STACK,
                                         "layout-manager", clutter_bin_layout_new (), NULL);

  self->prompt_box = prompt_box;
  self->clock = clock;
  clutter_actor_add_child (CLUTTER_ACTOR (self), prompt_box);
  clutter_actor_add_child (CLUTTER_ACTOR (self), clock);
  return self;
}

static void
unlock_stack_set_progress (ShellUnlockStack *self,
                           double            progress)
{
  if (self->progress == progress)
    return;
  self->progress = progress;
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

/* Layout: the stack centered, notifications below, the indicators and
 * buttons in the bottom corners */

#define SHELL_TYPE_UNLOCK_DIALOG_LAYOUT (shell_unlock_dialog_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellUnlockDialogLayout, shell_unlock_dialog_layout,
                      SHELL, UNLOCK_DIALOG_LAYOUT, ClutterLayoutManager)

struct _ShellUnlockDialogLayout
{
  ClutterLayoutManager parent_instance;
  ShellUnlockStack *stack;
  ClutterActor *notifications;
  ClutterActor *auth_indicator;
  ClutterActor *bottom_button_group;
};

G_DEFINE_FINAL_TYPE (ShellUnlockDialogLayout, shell_unlock_dialog_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
unlock_layout_get_preferred_width (ClutterLayoutManager *manager,
                                   ClutterActor         *container,
                                   float                 for_height,
                                   float                *min,
                                   float                *nat)
{
  clutter_actor_get_preferred_width (CLUTTER_ACTOR (SHELL_UNLOCK_DIALOG_LAYOUT (manager)->stack),
                                     for_height, min, nat);
}

static void
unlock_layout_get_preferred_height (ClutterLayoutManager *manager,
                                    ClutterActor         *container,
                                    float                 for_width,
                                    float                *min,
                                    float                *nat)
{
  clutter_actor_get_preferred_height (CLUTTER_ACTOR (SHELL_UNLOCK_DIALOG_LAYOUT (manager)->stack),
                                      for_width, min, nat);
}

static void
allocate_corner (ClutterActor          *actor,
                 const ClutterActorBox *box,
                 gboolean               start)
{
  ClutterActorBox child;
  float nat_w, nat_h;
  gboolean rtl;

  if (!clutter_actor_is_visible (actor))
    return;

  clutter_actor_get_preferred_size (actor, NULL, NULL, &nat_w, &nat_h);
  rtl = shell_util_is_rtl (actor);
  child.x1 = (start != rtl) ? box->x1 : box->x2 - nat_w;
  child.y1 = box->y2 - nat_h;
  child.x2 = child.x1 + nat_w;
  child.y2 = child.y1 + nat_h;
  clutter_actor_allocate (actor, &child);
}

static void
unlock_layout_allocate (ClutterLayoutManager  *manager,
                        ClutterActor          *container,
                        const ClutterActorBox *box)
{
  ShellUnlockDialogLayout *self = SHELL_UNLOCK_DIALOG_LAYOUT (manager);
  float width = box->x2 - box->x1, height = box->y2 - box->y1;
  float tenth = height / 10.0f, center_y = height / 2.0f;
  float stack_w, stack_h, notif_w, notif_h, column_w, column_x1, max_notif_h, offset_y, stack_y;
  ClutterActorBox child;

  clutter_actor_get_preferred_size (CLUTTER_ACTOR (self->stack), NULL, NULL, &stack_w, &stack_h);
  clutter_actor_get_preferred_size (self->notifications, NULL, NULL, &notif_w, &notif_h);

  column_w = MAX (stack_w, notif_w);
  column_x1 = floorf ((width - column_w) / 2.0f);

  /* Notifications */
  max_notif_h = MIN (notif_h, height - tenth - stack_h);
  child = (ClutterActorBox) { column_x1, height - max_notif_h, column_x1 + column_w, height };
  clutter_actor_allocate (self->notifications, &child);

  /* The stack; the offset only applies to the prompt, so it fades with
   * the crossfade */
  offset_y = AUTH_PROMPT_VERTICAL_CENTER_OFFSET * self->stack->progress;
  stack_y = MIN (floorf (center_y - stack_h / 2.0f) + offset_y, height - stack_h - max_notif_h);
  child = (ClutterActorBox) { column_x1, stack_y, column_x1 + column_w, stack_y + stack_h };
  clutter_actor_allocate (CLUTTER_ACTOR (self->stack), &child);

  allocate_corner (self->auth_indicator, box, TRUE);
  allocate_corner (self->bottom_button_group, box, FALSE);
}

static void
shell_unlock_dialog_layout_class_init (ShellUnlockDialogLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  layout_class->get_preferred_width = unlock_layout_get_preferred_width;
  layout_class->get_preferred_height = unlock_layout_get_preferred_height;
  layout_class->allocate = unlock_layout_allocate;
}

static void
shell_unlock_dialog_layout_init (ShellUnlockDialogLayout *self)
{
}

/* The dialog */

struct _ShellUnlockDialog
{
  StWidget parent_instance;

  GdmClient *client;
  StAdjustment *adjustment;
  ShellSwipeTracker *swipe_tracker;
  ClutterAction *key_controller;

  ClutterActor *background_group;
  GPtrArray *bg_managers;

  ActUserManager *user_manager;
  ActUser *user;
  char *user_name;

  ClutterActor *prompt_box;
  ShellLockClock *clock;
  ShellUnlockStack *stack;
  ClutterActor *active_page;
  ShellAuthPrompt *auth_prompt;

  ShellLockNotifications *notifications;
  ClutterActor *bottom_button_group;
  ClutterActor *other_user_button;
  ShellAuthMenuButton *auth_menu_button;
  ShellAuthMenuButton *auth_indicator;
  JsonObject *selected_auth_mechanism;

  GSettings *screensaver_settings;
  GSettings *lockdown_settings;
  MetaIdleMonitor *idle_monitor;
  guint idle_watch_id;

  gboolean allow_cancel;
  gboolean auth_blocked;
  gboolean is_modal;
  ClutterGrab *grab;
};

G_DEFINE_FINAL_TYPE (ShellUnlockDialog, shell_unlock_dialog, ST_TYPE_WIDGET)

enum { FAILED, WAKE_UP_SCREEN, N_SIGNALS };
static guint signals[N_SIGNALS];

static void show_prompt (ShellUnlockDialog *self);
static void show_clock (ShellUnlockDialog *self);

static void
update_user_switch_visibility (ShellUnlockDialog *self)
{
  gboolean multiple = FALSE;

  g_object_get (self->user_manager, "has-multiple-users", &multiple, NULL);
  shell_actor_set_visible (self->other_user_button,
                           act_user_manager_can_switch (self->user_manager) && multiple &&
                           g_settings_get_boolean (self->screensaver_settings, "user-switch-enabled") &&
                           !g_settings_get_boolean (self->lockdown_settings, "disable-user-switching") &&
                           clutter_actor_is_visible (self->prompt_box));
}

static void
set_transition_progress (ShellUnlockDialog *self,
                         double             progress)
{
  float scale_in = FADE_OUT_SCALE + (1 - FADE_OUT_SCALE) * progress;
  float scale_out = FADE_OUT_SCALE + (1 - FADE_OUT_SCALE) * (1 - progress);
  int scale = shell_global_get_scale_factor (shell_global_get ());
  gboolean motion = shell_ease_use_motion ();

  unlock_stack_set_progress (self->stack, progress);

  shell_actor_set_visible (self->prompt_box, progress > 0);
  shell_actor_set_visible (CLUTTER_ACTOR (self->clock), progress < 1);

  clutter_actor_set_reactive (self->other_user_button, progress > 0);
  st_widget_set_can_focus (ST_WIDGET (self->other_user_button), progress > 0);

  clutter_actor_set_opacity (CLUTTER_ACTOR (self->auth_indicator), 255 * progress);
  clutter_actor_set_scale (CLUTTER_ACTOR (self->auth_indicator), scale_in, scale_in);
  update_user_switch_visibility (self);

  clutter_actor_set_opacity (self->prompt_box, 255 * progress);
  if (motion)
    {
      clutter_actor_set_scale (self->prompt_box, scale_in, scale_in);
      clutter_actor_set_translation (self->prompt_box, 0, FADE_OUT_TRANSLATION * (1 - progress) * scale, 0);
    }

  clutter_actor_set_opacity (CLUTTER_ACTOR (self->clock), 255 * (1 - progress));
  if (motion)
    {
      clutter_actor_set_scale (CLUTTER_ACTOR (self->clock), scale_out, scale_out);
      clutter_actor_set_translation (CLUTTER_ACTOR (self->clock), 0, -FADE_OUT_TRANSLATION * progress * scale, 0);
    }

  clutter_actor_set_opacity (self->bottom_button_group, 255 * progress);
  if (motion)
    clutter_actor_set_scale (self->bottom_button_group, scale_in, scale_in);
}

static void
on_adjustment_value (ShellUnlockDialog *self)
{
  set_transition_progress (self, st_adjustment_get_value (self->adjustment));
}

/* Backgrounds */

static void
update_background_effects (ShellUnlockDialog *self)
{
  for (ClutterActor *w = clutter_actor_get_first_child (self->background_group); w;
       w = clutter_actor_get_next_sibling (w))
    {
      ClutterEffect *effect = clutter_actor_get_effect (w, "blur");

      if (!effect)
        continue;
      shell_blur_effect_set_brightness (SHELL_BLUR_EFFECT (effect), BLUR_BRIGHTNESS);
      shell_blur_effect_set_radius (SHELL_BLUR_EFFECT (effect), BLUR_RADIUS * shell_global_get_scale_factor (shell_global_get ()));
    }
}

static void
update_backgrounds (ShellUnlockDialog *self)
{
  int n = shell_layout_manager_get_n_monitors (shell_layout_manager_get_default ());

  g_ptr_array_set_size (self->bg_managers, 0);
  clutter_actor_destroy_all_children (self->background_group);

  for (int i = 0; i < n; i++)
    {
      ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (shell_layout_manager_get_default (), i);
      ClutterActor *widget = g_object_new (ST_TYPE_WIDGET,
                                           "style-class", "screen-shield-background",
                                           "x", (float) shell_layout_monitor_get_x (monitor),
                                           "y", (float) shell_layout_monitor_get_y (monitor),
                                           "width", (float) shell_layout_monitor_get_width (monitor),
                                           "height", (float) shell_layout_monitor_get_height (monitor),
                                           NULL);
      ClutterEffect *blur = CLUTTER_EFFECT (shell_blur_effect_new ());

      clutter_actor_add_effect_with_name (widget, "blur", blur);
      g_ptr_array_add (self->bg_managers,
                       g_object_new (SHELL_TYPE_BACKGROUND_MANAGER, "container", widget,
                                     "monitor-index", i, "control-position", FALSE, NULL));
      clutter_actor_add_child (self->background_group, widget);
    }
  update_background_effects (self);
}

static void
bg_manager_destroy (gpointer data)
{
  shell_background_manager_destroy (data);
  g_object_unref (data);
}

/* The prompt */

static void
update_auth_blocked (ShellUnlockDialog *self)
{
  if (self->auth_prompt)
    shell_auth_prompt_set_auth_blocked (self->auth_prompt, self->auth_blocked);
}

static void
on_fail (ShellUnlockDialog *self)
{
  show_clock (self);
  g_signal_emit (self, signals[FAILED], 0);
}

static void
on_prompt_reset (ShellAuthPrompt    *prompt,
                 ShellAuthResetType  reset_type,
                 ShellUnlockDialog  *self)
{
  const char *user_name = NULL;

  if (reset_type != SHELL_AUTH_RESET_DONT_PROVIDE_USERNAME)
    {
      shell_auth_prompt_set_user (prompt, G_OBJECT (self->user));
      user_name = self->user_name;
    }
  shell_auth_prompt_begin (prompt, user_name, NULL);
}

static void
on_loading (ShellAuthPrompt   *prompt,
            gboolean           loading,
            ShellUnlockDialog *self)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->auth_menu_button), !loading);
}

static void
select_auth_mechanism (ShellUnlockDialog *self,
                       JsonObject        *mechanism)
{
  if (!shell_auth_prompt_select_mechanism (self->auth_prompt, mechanism))
    {
      if (self->selected_auth_mechanism)
        shell_auth_menu_button_set_active_item (self->auth_menu_button,
                                                self->selected_auth_mechanism);
      return;
    }

  g_clear_pointer (&self->selected_auth_mechanism, json_object_unref);
  self->selected_auth_mechanism = json_object_ref (mechanism);
  clock_select_auth_hint (self->clock, shell_auth_mechanism_get_string (mechanism, "hint"));
}

static void
on_mechanisms_changed (ShellAuthPrompt   *prompt,
                       JsonArray         *mechanisms,
                       JsonObject        *selected,
                       ShellUnlockDialog *self)
{
  g_autoptr (JsonObject) criteria = json_object_new ();

  json_object_set_string_member (criteria, "sectionName", PRIMARY_UNLOCK_METHOD_SECTION_NAME);
  shell_auth_menu_button_clear_items (self->auth_menu_button, criteria);
  shell_auth_menu_button_clear_items (self->auth_indicator, NULL);

  if (json_array_get_length (mechanisms) == 0)
    return;

  for (guint i = 0; i < json_array_get_length (mechanisms); i++)
    {
      JsonObject *m = json_array_get_object_element (mechanisms, i);

      if (shell_auth_mechanism_get_boolean (m, "selectable"))
        {
          g_autoptr (JsonObject) item = json_object_new ();
          g_autoptr (GList) members = json_object_get_members (m);

          json_object_set_string_member (item, "sectionName", PRIMARY_UNLOCK_METHOD_SECTION_NAME);
          for (GList *l = members; l; l = l->next)
            json_object_set_member (item, l->data, json_node_copy (json_object_get_member (m, l->data)));
          shell_auth_menu_button_add_item (self->auth_menu_button, item);
        }
      else
        {
          shell_auth_menu_button_add_item (self->auth_indicator, m);
        }
    }

  if (json_object_get_size (selected) > 0)
    shell_auth_menu_button_set_active_item (self->auth_menu_button, selected);

  shell_auth_menu_button_update_description_label (self->auth_indicator);
}

static void
on_active_item_changed (ShellAuthMenuButton *button,
                        const char          *section,
                        ShellUnlockDialog   *self)
{
  g_autoptr (JsonObject) mechanism = shell_auth_menu_button_get_active_item (button, NULL);

  if (!mechanism)
    return;

  select_auth_mechanism (self, mechanism);
  shell_auth_menu_button_close_menu (button);
}

/* Switch User: the jump to the login screen belongs to the one prompt being
 * cancelled, made once it is gone and the clock has crossfaded in, as in
 * GNOME's JS, so a later prompt (after coming back to this session with
 * Ctrl+Alt+Fn) never sends the user to the greeter again. */
static void
goto_login_on_destroy (ShellAuthPrompt *prompt,
                       gpointer         data)
{
  gdm_goto_login_session_sync (NULL, NULL);
}

static void
disarm_goto_login (ShellUnlockDialog *self)
{
  if (self->auth_prompt)
    g_signal_handlers_disconnect_by_func (self->auth_prompt, goto_login_on_destroy, NULL);
}

static void
ensure_auth_prompt (ShellUnlockDialog *self)
{
  ShellAuthPromptStatus status;

  if (!self->auth_prompt)
    {
      self->auth_prompt = shell_auth_prompt_new (self->client, SHELL_AUTH_PROMPT_UNLOCK_ONLY);
      g_signal_connect_swapped (self->auth_prompt, "failed", G_CALLBACK (on_fail), self);
      g_signal_connect_swapped (self->auth_prompt, "cancelled", G_CALLBACK (on_fail), self);
      g_signal_connect (self->auth_prompt, "reset", G_CALLBACK (on_prompt_reset), self);
      g_signal_connect (self->auth_prompt, "loading", G_CALLBACK (on_loading), self);
      g_signal_connect (self->auth_prompt, "mechanisms-changed", G_CALLBACK (on_mechanisms_changed), self);
      clutter_actor_add_child (self->prompt_box, CLUTTER_ACTOR (self->auth_prompt));
    }
  else
    {
      /* Back to a prompt Switch User cancelled, before it was gone: the
       * user changed their mind, and its later end must not switch */
      disarm_goto_login (self);
    }

  status = shell_auth_prompt_get_verification_status (self->auth_prompt);
  if (status == SHELL_AUTH_PROMPT_NOT_VERIFYING ||
      status == SHELL_AUTH_PROMPT_VERIFICATION_CANCELLED ||
      status == SHELL_AUTH_PROMPT_VERIFICATION_FAILED)
    {
      shell_auth_prompt_reset (self->auth_prompt, FALSE, FALSE);
      shell_auth_prompt_update_sensitivity (self->auth_prompt,
                                            status == SHELL_AUTH_PROMPT_NOT_VERIFYING);
    }

  update_auth_blocked (self);
}

static void
maybe_destroy_auth_prompt (ShellUnlockDialog *self)
{
  ClutterActor *focus = clutter_stage_get_key_focus (shell_global_get_stage (shell_global_get ()));

  if (!focus ||
      (self->auth_prompt && clutter_actor_contains (CLUTTER_ACTOR (self->auth_prompt), focus)) ||
      focus == self->other_user_button)
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));

  if (self->auth_prompt)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (self->auth_prompt));
      self->auth_prompt = NULL;
      shell_auth_menu_button_clear_items (self->auth_indicator, NULL);
    }
}

static void
ease_adjustment (ShellUnlockDialog    *self,
                 double                value,
                 guint                 duration,
                 ClutterAnimationMode  mode,
                 gboolean              destroy_prompt_after);

static void
show_clock (ShellUnlockDialog *self)
{
  if (self->active_page == CLUTTER_ACTOR (self->clock))
    return;

  self->active_page = CLUTTER_ACTOR (self->clock);
  ease_adjustment (self, 0, CROSSFADE_TIME, CLUTTER_EASE_OUT_QUAD, TRUE);
}

static void
show_prompt (ShellUnlockDialog *self)
{
  ensure_auth_prompt (self);

  if (self->active_page == self->prompt_box)
    return;

  self->active_page = self->prompt_box;
  ease_adjustment (self, 1, CROSSFADE_TIME, CLUTTER_EASE_OUT_QUAD, FALSE);
}

static void
on_adjustment_eased (ClutterTimeline *timeline,
                     gboolean         finished,
                     gpointer         data)
{
  ShellUnlockDialog *self = data;

  if (finished && self->active_page == CLUTTER_ACTOR (self->clock))
    maybe_destroy_auth_prompt (self);
}

static void
ease_adjustment (ShellUnlockDialog    *self,
                 double                value,
                 guint                 duration,
                 ClutterAnimationMode  mode,
                 gboolean              destroy_prompt_after)
{
  ClutterTransition *transition;

  st_adjustment_remove_transition (self->adjustment, "value");
  duration = shell_ease_adjust_time (duration);

  if (duration == 0 || !clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    {
      st_adjustment_set_value (self->adjustment, value);
      if (destroy_prompt_after || self->active_page == CLUTTER_ACTOR (self->clock))
        maybe_destroy_auth_prompt (self);
      return;
    }

  transition = clutter_property_transition_new ("value");
  clutter_transition_set_to (transition, G_TYPE_DOUBLE, value);
  clutter_timeline_set_duration (CLUTTER_TIMELINE (transition), duration);
  clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (transition), mode);
  clutter_transition_set_remove_on_complete (transition, TRUE);
  g_signal_connect_object (transition, "stopped", G_CALLBACK (on_adjustment_eased), self, 0);
  st_adjustment_add_transition (self->adjustment, "value", transition);
  g_object_unref (transition);
}

/* Input */

static gboolean
on_key_press (ClutterKeyController *controller,
              ShellUnlockDialog    *self)
{
  uint32_t keyval = 0;
  gunichar unichar = 0;

  if (self->active_page == self->prompt_box ||
      (self->prompt_box && clutter_actor_is_visible (self->prompt_box)))
    return CLUTTER_EVENT_PROPAGATE;

  clutter_key_controller_get_key (controller, &keyval, NULL, &unichar);
  if (keyval == CLUTTER_KEY_Shift_L || keyval == CLUTTER_KEY_Shift_R ||
      keyval == CLUTTER_KEY_Shift_Lock || keyval == CLUTTER_KEY_Caps_Lock)
    return CLUTTER_EVENT_PROPAGATE;

  show_prompt (self);

  if (g_unichar_isprint (unichar))
    shell_auth_prompt_start_preemptive_input (self->auth_prompt, unichar);

  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_discrete_scroll (ClutterScrollController *controller,
                    ClutterSprite           *sprite,
                    ClutterScrollSource      source,
                    double                   dx,
                    double                   dy,
                    ShellUnlockDialog       *self)
{
  if (dy < 0)
    show_clock (self);
  else if (dy > 0)
    show_prompt (self);
}

static void
on_click (ClutterGesture    *gesture,
          ShellUnlockDialog *self)
{
  show_prompt (self);
}

static void
on_swipe_begin (ShellSwipeTracker *tracker,
                guint              monitor,
                ShellUnlockDialog *self)
{
  double progress, points[] = { 0, 1 };

  if ((int) monitor != shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    return;

  st_adjustment_remove_transition (self->adjustment, "value");
  ensure_auth_prompt (self);

  progress = st_adjustment_get_value (self->adjustment);
  shell_swipe_tracker_confirm_swipe (tracker, clutter_actor_get_height (CLUTTER_ACTOR (self->stack)),
                                     points, G_N_ELEMENTS (points), progress, round (progress));
}

static void
on_swipe_update (ShellSwipeTracker *tracker,
                 double             progress,
                 ShellUnlockDialog *self)
{
  st_adjustment_set_value (self->adjustment, progress);
}

static void
on_swipe_end (ShellSwipeTracker *tracker,
              guint64            duration,
              double             end_progress,
              ShellUnlockDialog *self)
{
  self->active_page = end_progress ? self->prompt_box : CLUTTER_ACTOR (self->clock);
  ease_adjustment (self, end_progress, duration, CLUTTER_EASE_OUT_CUBIC, FALSE);
}

static void
on_other_user_clicked (StButton          *button,
                       int                mouse_button,
                       ShellUnlockDialog *self)
{
  if (!self->auth_prompt)
    {
      gdm_goto_login_session_sync (NULL, NULL);
      return;
    }

  /* Unlocking is under way; cancel would do nothing */
  if (shell_auth_prompt_get_verification_status (self->auth_prompt) ==
      SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED)
    return;

  disarm_goto_login (self);
  g_signal_connect (self->auth_prompt, "destroy", G_CALLBACK (goto_login_on_destroy), NULL);
  shell_auth_prompt_cancel (self->auth_prompt);

  /* A prompt in a later step of a multi-step flow steps back rather than
   * closing, so nothing would ever destroy it: switch now */
  if (self->auth_prompt && self->active_page != CLUTTER_ACTOR (self->clock))
    {
      disarm_goto_login (self);
      gdm_goto_login_session_sync (NULL, NULL);
    }
}

static void
on_escape (MetaIdleMonitor *monitor,
           guint            watch_id,
           gpointer         data)
{
  ShellUnlockDialog *self = data;

  if (self->auth_prompt && self->allow_cancel)
    shell_auth_prompt_cancel (self->auth_prompt);
}

static void
on_notifications_wake_up (ShellUnlockDialog *self)
{
  g_signal_emit (self, signals[WAKE_UP_SCREEN], 0);
}

/* Lifetime */

static void
shell_unlock_dialog_dispose (GObject *object)
{
  ShellUnlockDialog *self = SHELL_UNLOCK_DIALOG (object);

  shell_unlock_dialog_pop_modal (self);

  /* The prompt is destroyed with us as a child: its handlers must not run on
   * a half-disposed dialog, and a Switch User still crossfading must not
   * fire on unlock or logout. Dispose runs again at the last unref, after
   * the prompt is gone: drop the pointer. */
  disarm_goto_login (self);
  if (self->auth_prompt)
    g_signal_handlers_disconnect_by_data (self->auth_prompt, self);
  self->auth_prompt = NULL;

  if (self->idle_watch_id)
    meta_idle_monitor_remove_watch (self->idle_monitor, self->idle_watch_id);
  self->idle_watch_id = 0;

  if (self->swipe_tracker)
    shell_swipe_tracker_destroy (self->swipe_tracker);
  g_clear_object (&self->swipe_tracker);

  g_signal_handlers_disconnect_by_func (shell_layout_manager_get_default (), update_backgrounds, self);
  g_signal_handlers_disconnect_by_func (st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ())),
                                        update_background_effects, self);
  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);
  if (self->user_manager)
    g_signal_handlers_disconnect_by_data (self->user_manager, self);
  g_clear_object (&self->user_manager);
  g_clear_object (&self->screensaver_settings);
  g_clear_object (&self->lockdown_settings);

  if (self->bg_managers)
    g_ptr_array_set_size (self->bg_managers, 0);
  g_clear_pointer (&self->bg_managers, g_ptr_array_unref);
  /* A crossfade still running (unlocked mid-fade) holds the adjustment
   * past us and would go on notifying */
  if (self->adjustment)
    {
      st_adjustment_remove_transition (self->adjustment, "value");
      g_signal_handlers_disconnect_by_data (self->adjustment, self);
    }
  g_clear_object (&self->adjustment);
  g_clear_pointer (&self->selected_auth_mechanism, json_object_unref);
  g_clear_object (&self->client);

  shell_ctrl_alt_tab_manager_remove_group (shell_ctrl_alt_tab_manager_get_default (),
                                           CLUTTER_ACTOR (self));

  G_OBJECT_CLASS (shell_unlock_dialog_parent_class)->dispose (object);
}

static void
shell_unlock_dialog_finalize (GObject *object)
{
  g_free (SHELL_UNLOCK_DIALOG (object)->user_name);
  G_OBJECT_CLASS (shell_unlock_dialog_parent_class)->finalize (object);
}

static void
shell_unlock_dialog_class_init (ShellUnlockDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_unlock_dialog_dispose;
  G_OBJECT_CLASS (klass)->finalize = shell_unlock_dialog_finalize;

  signals[FAILED] = g_signal_new ("failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[WAKE_UP_SCREEN] = g_signal_new ("wake-up-screen", G_TYPE_FROM_CLASS (klass),
                                          G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_unlock_dialog_init (ShellUnlockDialog *self)
{
}

/**
 * shell_unlock_dialog_new:
 * @parent: the actor to add the dialog to
 *
 * Returns: (transfer none): the unlock screen
 */
ShellUnlockDialog *
shell_unlock_dialog_new (ClutterActor *parent)
{
  ShellUnlockDialog *self = g_object_new (SHELL_TYPE_UNLOCK_DIALOG,
                                          "accessible-role", ATK_ROLE_WINDOW,
                                          "style-class", "unlock-dialog",
                                          "visible", FALSE, "reactive", TRUE, NULL);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  const char *extensions[] = {
    gdm_user_verifier_choice_list_interface_info ()->name,
    gdm_user_verifier_custom_json_interface_info ()->name,
    NULL,
  };
  ClutterAction *scroll, *click;
  ClutterActor *main_box;
  ShellUnlockDialogLayout *main_layout;

  clutter_actor_add_child (parent, actor);

  self->client = gdm_client_new ();
  gdm_client_set_enabled_extensions (self->client, extensions);

  self->adjustment = g_object_new (ST_TYPE_ADJUSTMENT, "actor", self, "lower", 0.0, "upper", 2.0,
                                   "page-size", 1.0, "page-increment", 1.0, NULL);
  g_signal_connect_swapped (self->adjustment, "notify::value", G_CALLBACK (on_adjustment_value), self);

  self->swipe_tracker = shell_swipe_tracker_new (actor, CLUTTER_ORIENTATION_VERTICAL,
                                                 SHELL_ACTION_MODE_UNLOCK_SCREEN, TRUE, TRUE,
                                                 CLUTTER_PHASE_BUBBLE, "UnlockDialog swipe tracker");
  g_signal_connect (self->swipe_tracker, "begin", G_CALLBACK (on_swipe_begin), self);
  g_signal_connect (self->swipe_tracker, "update", G_CALLBACK (on_swipe_update), self);
  g_signal_connect (self->swipe_tracker, "end", G_CALLBACK (on_swipe_end), self);

  scroll = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_DISCRETE |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL);
  g_signal_connect (scroll, "scroll", G_CALLBACK (on_discrete_scroll), self);
  clutter_actor_add_action (actor, scroll);

  self->key_controller = clutter_key_controller_new (NULL);
  g_signal_connect (self->key_controller, "key-press", G_CALLBACK (on_key_press), self);
  clutter_actor_add_action (actor, self->key_controller);

  click = g_object_new (CLUTTER_TYPE_CLICK_GESTURE, NULL);
  g_signal_connect (click, "recognize", G_CALLBACK (on_click), self);
  clutter_actor_add_action (actor, click);

  /* Backgrounds */
  self->background_group = clutter_actor_new ();
  clutter_actor_add_child (actor, self->background_group);
  self->bg_managers = g_ptr_array_new_with_free_func (bg_manager_destroy);
  g_signal_connect_swapped (st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ())),
                            "notify::scale-factor", G_CALLBACK (update_background_effects), self);
  update_backgrounds (self);
  g_signal_connect_swapped (shell_layout_manager_get_default (), "monitors-changed",
                            G_CALLBACK (update_backgrounds), self);

  self->user_manager = g_object_ref (act_user_manager_get_default ());
  self->user_name = g_strdup (g_get_user_name ());
  self->user = g_object_ref (act_user_manager_get_user (self->user_manager, self->user_name));

  /* The prompt and clock */
  self->prompt_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_set_pivot_point (self->prompt_box, 0.5, 0.5);
  clutter_actor_hide (self->prompt_box);

  self->clock = lock_clock_new ();
  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self->clock), 0.5, 0.5);

  self->stack = unlock_stack_new (self->prompt_box, CLUTTER_ACTOR (self->clock));

  shell_ctrl_alt_tab_manager_add_group (shell_ctrl_alt_tab_manager_get_default (), actor,
                                        _("Unlock Window"), "dialog-password-symbolic",
                                        SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE);

  /* Notifications */
  self->notifications = lock_notifications_new ();
  g_signal_connect_swapped (self->notifications, "wake-up-screen",
                            G_CALLBACK (on_notifications_wake_up), self);

  self->bottom_button_group = g_object_new (ST_TYPE_BOX_LAYOUT,
                                            "style-class", "login-dialog-bottom-button-group", NULL);
  clutter_actor_set_pivot_point (self->bottom_button_group, 0.5, 0.5);

  self->other_user_button = g_object_new (ST_TYPE_BUTTON,
                                          "style-class", "login-dialog-button switch-user-button",
                                          "accessible-name", _("Log in as another user"),
                                          "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                          "reactive", FALSE,
                                          "x-align", CLUTTER_ACTOR_ALIGN_END,
                                          "y-align", CLUTTER_ACTOR_ALIGN_END,
                                          "label", _("Switch User…"), NULL);
  g_signal_connect (self->other_user_button, "clicked", G_CALLBACK (on_other_user_clicked), self);
  clutter_actor_add_child (self->bottom_button_group, self->other_user_button);

  self->auth_menu_button = shell_auth_menu_button_new (NULL, FALSE);
  g_object_set (self->auth_menu_button, "accessible-name", _("Login Options"),
                "y-align", CLUTTER_ACTOR_ALIGN_END, NULL);
  g_signal_connect (self->auth_menu_button, "active-item-changed",
                    G_CALLBACK (on_active_item_changed), self);
  clutter_actor_add_child (self->bottom_button_group, CLUTTER_ACTOR (self->auth_menu_button));

  self->auth_indicator = shell_auth_menu_button_new_indicator (TRUE);
  g_object_set (self->auth_indicator, "accessible-name", _("Background Authentication Methods"), NULL);
  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self->auth_indicator), 0.5, 0.5);

  self->screensaver_settings = g_settings_new (SCREENSAVER_SCHEMA);
  g_signal_connect_swapped (self->screensaver_settings, "changed::user-switch-enabled",
                            G_CALLBACK (update_user_switch_visibility), self);
  self->lockdown_settings = g_settings_new (LOCKDOWN_SCHEMA);
  g_signal_connect_swapped (self->lockdown_settings, "changed::disable-user-switching",
                            G_CALLBACK (update_user_switch_visibility), self);
  g_signal_connect_swapped (self->user, "notify::is-loaded",
                            G_CALLBACK (update_user_switch_visibility), self);
  g_signal_connect_swapped (self->user_manager, "notify::has-multiple-users",
                            G_CALLBACK (update_user_switch_visibility), self);

  /* Main box */
  main_box = g_object_new (ST_TYPE_WIDGET, NULL);
  clutter_actor_add_constraint (main_box, g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT,
                                                        "primary", TRUE, NULL));
  clutter_actor_add_child (main_box, CLUTTER_ACTOR (self->stack));
  clutter_actor_add_child (main_box, CLUTTER_ACTOR (self->notifications));
  clutter_actor_add_child (main_box, CLUTTER_ACTOR (self->auth_indicator));
  clutter_actor_add_child (main_box, self->bottom_button_group);
  main_layout = g_object_new (SHELL_TYPE_UNLOCK_DIALOG_LAYOUT, NULL);
  main_layout->stack = self->stack;
  main_layout->notifications = CLUTTER_ACTOR (self->notifications);
  main_layout->auth_indicator = CLUTTER_ACTOR (self->auth_indicator);
  main_layout->bottom_button_group = self->bottom_button_group;
  clutter_actor_set_layout_manager (main_box, CLUTTER_LAYOUT_MANAGER (main_layout));
  clutter_actor_add_child (actor, main_box);

  show_clock (self);
  set_transition_progress (self, 0);
  update_user_switch_visibility (self);

  self->idle_monitor = meta_backend_get_core_idle_monitor (shell_global_get_backend (shell_global_get ()));
  self->idle_watch_id = meta_idle_monitor_add_idle_watch (self->idle_monitor, IDLE_TIMEOUT * 1000,
                                                          on_escape, self, NULL);
  return self;
}

void
shell_unlock_dialog_set_allow_cancel (ShellUnlockDialog *self,
                                      gboolean           allow)
{
  self->allow_cancel = allow;
}

void
shell_unlock_dialog_set_auth_blocked (ShellUnlockDialog *self,
                                      gboolean           blocked)
{
  self->auth_blocked = blocked;
  update_auth_blocked (self);
}

void
shell_unlock_dialog_cancel (ShellUnlockDialog *self)
{
  if (self->auth_prompt)
    shell_auth_prompt_cancel (self->auth_prompt);
}

void
shell_unlock_dialog_finish (ShellUnlockDialog   *self,
                            ShellLockDialogDone  done,
                            gpointer             user_data)
{
  if (!self->auth_prompt)
    {
      done (user_data);
      return;
    }
  shell_auth_prompt_finish (self->auth_prompt, done, user_data);
}

gboolean
shell_unlock_dialog_open (ShellUnlockDialog *self)
{
  clutter_actor_show (CLUTTER_ACTOR (self));

  if (self->is_modal)
    return TRUE;

  self->grab = shell_global_push_modal (shell_global_get (),
                                        shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                                        SHELL_ACTION_MODE_UNLOCK_SCREEN);
  self->is_modal = TRUE;
  return TRUE;
}

void
shell_unlock_dialog_activate (ShellUnlockDialog *self)
{
  show_prompt (self);
}

void
shell_unlock_dialog_pop_modal (ShellUnlockDialog *self)
{
  if (!self->is_modal)
    return;

  if (self->grab)
    shell_global_pop_modal (shell_global_get (), self->grab);
  self->grab = NULL;
  self->is_modal = FALSE;
}
