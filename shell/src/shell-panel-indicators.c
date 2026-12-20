/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Top bar items of their own: the dwell click type, the accessibility menu
 * (and the accessibility switches the login screen shares), the screen
 * recording and screen sharing stop buttons, and the recording indicator.
 * Replaces js/ui/status/dwellClick.js, js/ui/status/accessibility.js and
 * js/ui/status/remoteAccess.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <meta/meta-backend.h>
#include <meta/meta-remote-access-controller.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-panel-indicators.h"
#include "shell-util.h"
#include "shell-schemas.h"

/* Dwell click */

#define MOUSE_A11Y_SCHEMA "org.gnome.desktop.a11y.mouse"
#define KEY_DWELL_CLICK_ENABLED "dwell-click-enabled"
#define KEY_DWELL_MODE "dwell-mode"

typedef struct
{
  const char *name;
  const char *icon;
  ClutterPointerA11yDwellClickType type;
} DwellMode;

static const DwellMode dwell_modes[] = {
  { N_("Single Click"), "pointer-primary-click-symbolic", CLUTTER_A11Y_DWELL_CLICK_TYPE_PRIMARY },
  { N_("Double Click"), "pointer-double-click-symbolic", CLUTTER_A11Y_DWELL_CLICK_TYPE_DOUBLE },
  { N_("Drag"), "pointer-drag-symbolic", CLUTTER_A11Y_DWELL_CLICK_TYPE_DRAG },
  { N_("Secondary Click"), "pointer-secondary-click-symbolic", CLUTTER_A11Y_DWELL_CLICK_TYPE_SECONDARY },
};

struct _ShellDwellClickIndicator
{
  ShellPanelButton parent_instance;

  StIcon *icon;
  GSettings *settings;
  ClutterSeat *seat;
};

G_DEFINE_FINAL_TYPE (ShellDwellClickIndicator, shell_dwell_click_indicator, SHELL_TYPE_PANEL_BUTTON)

static void
dwell_sync_visibility (ShellDwellClickIndicator *self)
{
  g_autofree char *mode = g_settings_get_string (self->settings, KEY_DWELL_MODE);

  shell_actor_set_visible (CLUTTER_ACTOR (self),
                           g_settings_get_boolean (self->settings, KEY_DWELL_CLICK_ENABLED) &&
                           g_strcmp0 (mode, "window") == 0);
}

static void
on_dwell_click_type_changed (ClutterSeat                      *seat,
                             ClutterPointerA11yDwellClickType  type,
                             ShellDwellClickIndicator         *self)
{
  for (guint i = 0; i < G_N_ELEMENTS (dwell_modes); i++)
    {
      if (dwell_modes[i].type == type)
        st_icon_set_icon_name (self->icon, dwell_modes[i].icon);
    }
}

static void
dwell_set_click_type (ShellDwellClickIndicator *self,
                      const DwellMode          *mode)
{
  clutter_seat_set_pointer_a11y_dwell_click_type (self->seat, mode->type);
  st_icon_set_icon_name (self->icon, mode->icon);
}

typedef struct
{
  ShellDwellClickIndicator *self;
  const DwellMode *mode;
} DwellAction;

static void
on_dwell_action (ClutterEvent *event,
                 gpointer      user_data)
{
  DwellAction *action = user_data;

  dwell_set_click_type (action->self, action->mode);
}

static void
shell_dwell_click_indicator_dispose (GObject *object)
{
  g_clear_object (&SHELL_DWELL_CLICK_INDICATOR (object)->settings);

  G_OBJECT_CLASS (shell_dwell_click_indicator_parent_class)->dispose (object);
}

static void
shell_dwell_click_indicator_class_init (ShellDwellClickIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_dwell_click_indicator_dispose;
}

static void
shell_dwell_click_indicator_init (ShellDwellClickIndicator *self)
{
}

ShellDwellClickIndicator *
shell_dwell_click_indicator_new (void)
{
  ShellDwellClickIndicator *self = g_object_new (SHELL_TYPE_DWELL_CLICK_INDICATOR,
                                                 "menu-alignment", 0.5f,
                                                 "accessible-name", _("Dwell Click"),
                                                 NULL);
  ShellPopupMenuBase *menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self));
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (stage));

  self->icon = g_object_new (ST_TYPE_ICON,
                             "style-class", "system-status-icon",
                             "icon-name", "pointer-primary-click-symbolic",
                             NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->icon));

  self->settings = g_settings_new (MOUSE_A11Y_SCHEMA);
  g_signal_connect_object (self->settings, "changed::" KEY_DWELL_CLICK_ENABLED,
                           G_CALLBACK (dwell_sync_visibility), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->settings, "changed::" KEY_DWELL_MODE,
                           G_CALLBACK (dwell_sync_visibility), self, G_CONNECT_SWAPPED);

  self->seat = clutter_backend_get_default_seat (backend);
  g_signal_connect_object (self->seat, "ptr-a11y-dwell-click-type-changed",
                           G_CALLBACK (on_dwell_click_type_changed), self, 0);

  for (guint i = 0; i < G_N_ELEMENTS (dwell_modes); i++)
    {
      DwellAction *action = g_new0 (DwellAction, 1);

      action->self = self;
      action->mode = &dwell_modes[i];
      shell_popup_menu_base_add_image_action (menu, _(dwell_modes[i].name), dwell_modes[i].icon,
                                              on_dwell_action, action, g_free);
    }

  dwell_set_click_type (self, &dwell_modes[0]);
  dwell_sync_visibility (self);

  return self;
}

/* Accessibility */

#define A11Y_SCHEMA "org.gnome.desktop.a11y"
#define KEY_ALWAYS_SHOW "always-show-universal-access-status"
#define KEY_TEXT_SCALING_FACTOR "text-scaling-factor"
#define DPI_FACTOR_LARGE 1.25

/* The switches of the accessibility menus */
typedef enum
{
  SHELL_ACCESSIBILITY_FEATURE_HIGH_CONTRAST,
  SHELL_ACCESSIBILITY_FEATURE_ZOOM,
  SHELL_ACCESSIBILITY_FEATURE_LARGE_TEXT,
  SHELL_ACCESSIBILITY_FEATURE_SCREEN_READER,
  SHELL_ACCESSIBILITY_FEATURE_SCREEN_KEYBOARD,
  SHELL_ACCESSIBILITY_FEATURE_VISUAL_ALERTS,
  SHELL_ACCESSIBILITY_FEATURE_STICKY_KEYS,
  SHELL_ACCESSIBILITY_FEATURE_SLOW_KEYS,
  SHELL_ACCESSIBILITY_FEATURE_BOUNCE_KEYS,
  SHELL_ACCESSIBILITY_FEATURE_MOUSE_KEYS,
  SHELL_N_ACCESSIBILITY_FEATURES,
} ShellAccessibilityFeature;

typedef struct
{
  const char *title;
  const char *icon_name;
  const char *schema;
  const char *key;
} Feature;

static const Feature features[SHELL_N_ACCESSIBILITY_FEATURES] = {
  [SHELL_ACCESSIBILITY_FEATURE_HIGH_CONTRAST] = {
    N_("High Contrast"), "accessibility-high-contrast-symbolic",
    "org.gnome.desktop.a11y.interface", "high-contrast" },
  [SHELL_ACCESSIBILITY_FEATURE_ZOOM] = {
    N_("Zoom"), "accessibility-zoom-symbolic",
    "org.gnome.desktop.a11y.applications", "screen-magnifier-enabled" },
  [SHELL_ACCESSIBILITY_FEATURE_LARGE_TEXT] = {
    N_("Large Text"), "accessibility-large-text-symbolic",
    INTERFACE_SCHEMA, KEY_TEXT_SCALING_FACTOR },
  [SHELL_ACCESSIBILITY_FEATURE_SCREEN_READER] = {
    N_("Screen Reader"), "accessibility-screen-reader-symbolic",
    "org.gnome.desktop.a11y.applications", "screen-reader-enabled" },
  [SHELL_ACCESSIBILITY_FEATURE_SCREEN_KEYBOARD] = {
    N_("Screen Keyboard"), "input-keyboard-symbolic",
    "org.gnome.desktop.a11y.applications", "screen-keyboard-enabled" },
  [SHELL_ACCESSIBILITY_FEATURE_VISUAL_ALERTS] = {
    N_("Visual Alerts"), "accessibility-visual-alerts-symbolic",
    "org.gnome.desktop.wm.preferences", "visual-bell" },
  [SHELL_ACCESSIBILITY_FEATURE_STICKY_KEYS] = {
    N_("Sticky Keys"), "accessibility-sticky-keys-symbolic",
    A11Y_KEYBOARD_SCHEMA, "stickykeys-enable" },
  [SHELL_ACCESSIBILITY_FEATURE_SLOW_KEYS] = {
    N_("Slow Keys"), "accessibility-slow-keys-symbolic",
    A11Y_KEYBOARD_SCHEMA, "slowkeys-enable" },
  [SHELL_ACCESSIBILITY_FEATURE_BOUNCE_KEYS] = {
    N_("Bounce Keys"), "accessibility-bounce-keys-symbolic",
    A11Y_KEYBOARD_SCHEMA, "bouncekeys-enable" },
  [SHELL_ACCESSIBILITY_FEATURE_MOUSE_KEYS] = {
    N_("Mouse Keys"), "accessibility-mouse-keys-symbolic",
    A11Y_KEYBOARD_SCHEMA, "mousekeys-enable" },
};

/* Large Text is a text scaling factor above 1, not a boolean key: keep a
 * boolean property in sync with the factor, writing 1.25 or resetting it.
 */
typedef struct
{
  GObject *target;
  char *property;
  GSettings *settings;
  gulong notify_id;
} LargeText;

static void
large_text_free (gpointer data)
{
  LargeText *lt = data;

  /* Freed with the target, which has dropped its handlers by then */
  g_clear_object (&lt->settings);
  g_free (lt->property);
  g_free (lt);
}

static void
large_text_sync (GSettings *settings,
                 const char *key,
                 LargeText  *lt)
{
  gboolean active = g_settings_get_double (settings, KEY_TEXT_SCALING_FACTOR) > 1.0;

  g_signal_handler_block (lt->target, lt->notify_id);
  g_object_set (lt->target, lt->property, active, NULL);
  g_signal_handler_unblock (lt->target, lt->notify_id);
}

static void
large_text_changed (GObject    *target,
                    GParamSpec *pspec,
                    LargeText  *lt)
{
  gboolean active;

  g_object_get (target, lt->property, &active, NULL);
  if (active)
    g_settings_set_double (lt->settings, KEY_TEXT_SCALING_FACTOR, DPI_FACTOR_LARGE);
  else
    g_settings_reset (lt->settings, KEY_TEXT_SCALING_FACTOR);
}

static void
bind_large_text (GObject    *target,
                 const char *property,
                 const char *sensitive_property)
{
  LargeText *lt = g_new0 (LargeText, 1);
  g_autofree char *detail = g_strdup_printf ("notify::%s", property);

  lt->target = target;
  lt->property = g_strdup (property);
  lt->settings = g_settings_new (INTERFACE_SCHEMA);
  lt->notify_id = g_signal_connect (target, detail, G_CALLBACK (large_text_changed), lt);
  g_signal_connect (lt->settings, "changed::" KEY_TEXT_SCALING_FACTOR,
                    G_CALLBACK (large_text_sync), lt);
  g_object_set_data_full (target, "shell-large-text", lt, large_text_free);

  g_settings_bind_writable (lt->settings, KEY_TEXT_SCALING_FACTOR,
                            target, sensitive_property, FALSE);
  large_text_sync (lt->settings, NULL, lt);
}

static void
bind_feature (ShellAccessibilityFeature  feature,
              GObject                   *target,
              const char                *property,
              const char                *sensitive_property)
{
  g_autoptr (GSettings) settings = NULL;

  if (feature == SHELL_ACCESSIBILITY_FEATURE_LARGE_TEXT)
    {
      bind_large_text (target, property, sensitive_property);
      return;
    }

  settings = g_settings_new (features[feature].schema);
  g_settings_bind (settings, features[feature].key, target, property, G_SETTINGS_BIND_DEFAULT);
}

static ShellQuickToggle *
accessibility_toggle_new (ShellAccessibilityFeature feature)
{
  ShellQuickToggle *toggle;

  toggle = g_object_new (SHELL_TYPE_QUICK_TOGGLE,
                         "title", _(features[feature].title),
                         "icon-name", features[feature].icon_name,
                         "toggle-mode", TRUE,
                         NULL);
  bind_feature (feature, G_OBJECT (toggle), "checked", "reactive");

  return toggle;
}

/**
 * shell_accessibility_add_toggles:
 * @menu: a Quick Settings menu
 * @column_span: the columns each toggle takes
 *
 * Adds a toggle for each accessibility feature of the accessibility menu,
 * as the login screen shows them.
 */
void
shell_accessibility_add_toggles (ShellQuickSettingsMenu *menu,
                                 int                     column_span)
{
  g_return_if_fail (SHELL_IS_QUICK_SETTINGS_MENU (menu));

  for (int i = 0; i < SHELL_N_ACCESSIBILITY_FEATURES; i++)
    shell_quick_settings_menu_add_item (menu, CLUTTER_ACTOR (accessibility_toggle_new (i)), column_span);
}

struct _ShellAccessibilityIndicator
{
  ShellPanelButton parent_instance;

  GSettings *settings;
  guint sync_id;
};

G_DEFINE_FINAL_TYPE (ShellAccessibilityIndicator, shell_accessibility_indicator, SHELL_TYPE_PANEL_BUTTON)

static void
a11y_sync_visibility (ShellAccessibilityIndicator *self)
{
  ShellPopupMenuBase *menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self));
  g_autoptr (GList) items = shell_popup_menu_base_get_menu_items (menu);
  gboolean visible = g_settings_get_boolean (self->settings, KEY_ALWAYS_SHOW);

  self->sync_id = 0;

  for (GList *l = items; l && !visible; l = l->next)
    {
      if (SHELL_IS_POPUP_SWITCH_MENU_ITEM (l->data))
        visible = shell_popup_switch_menu_item_get_state (l->data);
    }

  shell_actor_set_visible (CLUTTER_ACTOR (self), visible);
}

static void
a11y_queue_sync (ShellAccessibilityIndicator *self)
{
  if (self->sync_id)
    return;

  self->sync_id = g_idle_add_once ((GSourceOnceFunc) a11y_sync_visibility, self);
  g_source_set_name_by_id (self->sync_id, "[nitronic-shell] a11y_sync_visibility");
}

static void
shell_accessibility_indicator_dispose (GObject *object)
{
  ShellAccessibilityIndicator *self = SHELL_ACCESSIBILITY_INDICATOR (object);

  g_clear_handle_id (&self->sync_id, g_source_remove);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_accessibility_indicator_parent_class)->dispose (object);
}

static void
shell_accessibility_indicator_class_init (ShellAccessibilityIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_accessibility_indicator_dispose;
}

static void
shell_accessibility_indicator_init (ShellAccessibilityIndicator *self)
{
}

ShellAccessibilityIndicator *
shell_accessibility_indicator_new (void)
{
  ShellAccessibilityIndicator *self = g_object_new (SHELL_TYPE_ACCESSIBILITY_INDICATOR,
                                                    "menu-alignment", 0.5f,
                                                    "accessible-name", _("Accessibility"),
                                                    NULL);
  ShellPopupMenuBase *menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self));
  ClutterActor *icon;

  icon = g_object_new (ST_TYPE_ICON,
                       "style-class", "system-status-icon",
                       "icon-name", "accessibility-menu-symbolic",
                       NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), icon);

  self->settings = g_settings_new (A11Y_SCHEMA);
  g_signal_connect_object (self->settings, "changed::" KEY_ALWAYS_SHOW,
                           G_CALLBACK (a11y_queue_sync), self, G_CONNECT_SWAPPED);

  for (int i = 0; i < SHELL_N_ACCESSIBILITY_FEATURES; i++)
    {
      ShellPopupSwitchMenuItem *item = shell_popup_switch_menu_item_new (_(features[i].title), FALSE);

      bind_feature (i, G_OBJECT (item), "state", "sensitive");
      g_signal_connect_object (item, "notify::state", G_CALLBACK (a11y_queue_sync),
                               self, G_CONNECT_SWAPPED);
      shell_popup_menu_base_add_menu_item (menu, G_OBJECT (item), -1);
    }

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (menu, _("Accessibility Settings"),
                                             "nitronic-universal-access-panel.desktop");

  a11y_sync_visibility (self);

  return self;
}

/* Remote access handles */

static MetaRemoteAccessController *
get_controller (void)
{
  return meta_backend_get_remote_access_controller (shell_global_get_backend (shell_global_get ()));
}

static gboolean
handle_is_recording (MetaRemoteAccessHandle *handle)
{
  gboolean recording = FALSE;

  g_object_get (handle, "is-recording", &recording, NULL);
  return recording;
}

/* Screen recording stop button */

struct _ShellScreenRecordingIndicator
{
  ShellPanelButtonBox parent_instance;

  StLabel *label;
  gboolean in_progress;
  guint seconds;
  guint tick_id;
};

enum
{
  REC_PROP_0,
  REC_PROP_SCREENCAST_IN_PROGRESS,
  REC_N_PROPS
};

enum
{
  REC_STOP,
  REC_N_SIGNALS
};

static GParamSpec *rec_props[REC_N_PROPS];
static guint rec_signals[REC_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellScreenRecordingIndicator, shell_screen_recording_indicator, SHELL_TYPE_PANEL_BUTTON_BOX)

static void
recording_update_label (ShellScreenRecordingIndicator *self)
{
  g_autofree char *text = g_strdup_printf ("%u:%02u", self->seconds / 60, self->seconds % 60);

  st_label_set_text (self->label, text);
}

static gboolean
recording_tick (gpointer user_data)
{
  ShellScreenRecordingIndicator *self = user_data;

  self->seconds++;
  recording_update_label (self);
  return G_SOURCE_CONTINUE;
}

static void
recording_set_in_progress (ShellScreenRecordingIndicator *self,
                           gboolean                       in_progress)
{
  if (self->in_progress == in_progress)
    return;
  self->in_progress = in_progress;

  g_clear_handle_id (&self->tick_id, g_source_remove);

  if (in_progress)
    {
      clutter_actor_show (CLUTTER_ACTOR (self));
      self->seconds = 0;
      recording_update_label (self);
      self->tick_id = g_timeout_add (1000, recording_tick, self);
      g_source_set_name_by_id (self->tick_id, "[nitronic-shell] screen recording indicator tick");
    }
  else
    {
      clutter_actor_hide (CLUTTER_ACTOR (self));
    }

  g_object_notify_by_pspec (G_OBJECT (self), rec_props[REC_PROP_SCREENCAST_IN_PROGRESS]);
}

static void
on_recording_click (ShellScreenRecordingIndicator *self)
{
  g_signal_emit (self, rec_signals[REC_STOP], 0);
}

static void
shell_screen_recording_indicator_dispose (GObject *object)
{
  g_clear_handle_id (&SHELL_SCREEN_RECORDING_INDICATOR (object)->tick_id, g_source_remove);

  G_OBJECT_CLASS (shell_screen_recording_indicator_parent_class)->dispose (object);
}

static void
shell_screen_recording_indicator_set_property (GObject      *object,
                                               guint         prop_id,
                                               const GValue *value,
                                               GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case REC_PROP_SCREENCAST_IN_PROGRESS:
      recording_set_in_progress (SHELL_SCREEN_RECORDING_INDICATOR (object), g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_screen_recording_indicator_get_property (GObject    *object,
                                               guint       prop_id,
                                               GValue     *value,
                                               GParamSpec *pspec)
{
  switch (prop_id)
    {
    case REC_PROP_SCREENCAST_IN_PROGRESS:
      g_value_set_boolean (value, SHELL_SCREEN_RECORDING_INDICATOR (object)->in_progress);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_screen_recording_indicator_class_init (ShellScreenRecordingIndicatorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_screen_recording_indicator_dispose;
  object_class->set_property = shell_screen_recording_indicator_set_property;
  object_class->get_property = shell_screen_recording_indicator_get_property;

  /**
   * ShellScreenRecordingIndicator:screencast-in-progress:
   *
   * Whether the screenshot UI is recording; the button shows with the time
   * recorded while it is.
   */
  rec_props[REC_PROP_SCREENCAST_IN_PROGRESS] =
    g_param_spec_boolean ("screencast-in-progress", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, REC_N_PROPS, rec_props);

  /**
   * ShellScreenRecordingIndicator::stop:
   *
   * The button was pressed: the recording should stop.
   */
  rec_signals[REC_STOP] =
    g_signal_new ("stop", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static ClutterAction *
press_gesture_new (void)
{
  ClutterAction *gesture = clutter_click_gesture_new ();

  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (gesture), TRUE);
  return gesture;
}

static void
shell_screen_recording_indicator_init (ShellScreenRecordingIndicator *self)
{
}

ShellScreenRecordingIndicator *
shell_screen_recording_indicator_new (void)
{
  ShellScreenRecordingIndicator *self;
  ClutterActor *box, *icon;
  ClutterAction *gesture;

  self = g_object_new (SHELL_TYPE_SCREEN_RECORDING_INDICATOR,
                       "reactive", TRUE,
                       "can-focus", TRUE,
                       "track-hover", TRUE,
                       "accessible-name", _("Stop Screencast"),
                       "accessible-role", ATK_ROLE_PUSH_BUTTON,
                       NULL);
  st_widget_add_style_class_name (ST_WIDGET (self), "screen-recording-indicator");

  box = CLUTTER_ACTOR (st_box_layout_new ());
  clutter_actor_add_child (CLUTTER_ACTOR (self), box);

  self->label = g_object_new (ST_TYPE_LABEL,
                              "text", "0:00",
                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->label));

  icon = g_object_new (ST_TYPE_ICON, "icon-name", "screencast-stop-symbolic", NULL);
  clutter_actor_add_child (box, icon);

  clutter_actor_hide (CLUTTER_ACTOR (self));

  gesture = press_gesture_new ();
  g_signal_connect_object (gesture, "recognize", G_CALLBACK (on_recording_click),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), gesture);

  return self;
}

/* Screen sharing stop button */

/* Shown at least this long, so a short share is still noticed */
#define MIN_SHARED_INDICATOR_VISIBLE_TIME_US (5 * G_TIME_SPAN_SECOND)

struct _ShellScreenSharingIndicator
{
  ShellPanelButtonBox parent_instance;

  GPtrArray *handles;
  gint64 visible_time_us;
  guint hide_id;
};

G_DEFINE_FINAL_TYPE (ShellScreenSharingIndicator, shell_screen_sharing_indicator, SHELL_TYPE_PANEL_BUTTON_BOX)

static void
sharing_hide (gpointer user_data)
{
  ShellScreenSharingIndicator *self = user_data;

  self->hide_id = 0;
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

static void
sharing_sync (ShellScreenSharingIndicator *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  g_clear_handle_id (&self->hide_id, g_source_remove);

  if (self->handles->len > 0)
    {
      if (!clutter_actor_is_visible (actor))
        self->visible_time_us = g_get_monotonic_time ();
      clutter_actor_show (actor);
    }
  else if (clutter_actor_is_visible (actor))
    {
      gint64 since = g_get_monotonic_time () - self->visible_time_us;

      if (since >= MIN_SHARED_INDICATOR_VISIBLE_TIME_US)
        clutter_actor_hide (actor);
      else
        {
          self->hide_id = g_timeout_add_once ((MIN_SHARED_INDICATOR_VISIBLE_TIME_US - since) /
                                              G_TIME_SPAN_MILLISECOND,
                                              sharing_hide, self);
          g_source_set_name_by_id (self->hide_id, "[nitronic-shell] sharing indicator hide");
        }
    }
}

static void
on_sharing_handle_stopped (MetaRemoteAccessHandle      *handle,
                           ShellScreenSharingIndicator *self)
{
  g_signal_handlers_disconnect_by_data (handle, self);
  g_ptr_array_remove (self->handles, handle);
  sharing_sync (self);
}

static void
on_sharing_new_handle (MetaRemoteAccessController  *controller,
                       MetaRemoteAccessHandle      *handle,
                       ShellScreenSharingIndicator *self)
{
  if (handle_is_recording (handle))
    return;

  g_ptr_array_add (self->handles, g_object_ref (handle));
  g_signal_connect_object (handle, "stopped", G_CALLBACK (on_sharing_handle_stopped), self, 0);
  sharing_sync (self);
}

static void
on_sharing_click (ShellScreenSharingIndicator *self)
{
  g_autoptr (GPtrArray) handles = g_ptr_array_copy (self->handles, (GCopyFunc) g_object_ref, NULL);

  g_ptr_array_set_free_func (handles, g_object_unref);
  for (guint i = 0; i < handles->len; i++)
    meta_remote_access_handle_stop (handles->pdata[i]);
}

static void
shell_screen_sharing_indicator_dispose (GObject *object)
{
  ShellScreenSharingIndicator *self = SHELL_SCREEN_SHARING_INDICATOR (object);

  g_clear_handle_id (&self->hide_id, g_source_remove);
  if (self->handles)
    {
      for (guint i = 0; i < self->handles->len; i++)
        g_signal_handlers_disconnect_by_data (self->handles->pdata[i], self);
      g_clear_pointer (&self->handles, g_ptr_array_unref);
    }

  G_OBJECT_CLASS (shell_screen_sharing_indicator_parent_class)->dispose (object);
}

static void
shell_screen_sharing_indicator_class_init (ShellScreenSharingIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_screen_sharing_indicator_dispose;
}

static void
shell_screen_sharing_indicator_init (ShellScreenSharingIndicator *self)
{
  self->handles = g_ptr_array_new_with_free_func (g_object_unref);
}

ShellScreenSharingIndicator *
shell_screen_sharing_indicator_new (void)
{
  ShellScreenSharingIndicator *self;
  MetaRemoteAccessController *controller = get_controller ();
  ClutterActor *box;
  ClutterAction *gesture;

  self = g_object_new (SHELL_TYPE_SCREEN_SHARING_INDICATOR,
                       "reactive", TRUE,
                       "can-focus", TRUE,
                       "track-hover", TRUE,
                       "accessible-name", _("Stop Screen Sharing"),
                       "accessible-role", ATK_ROLE_PUSH_BUTTON,
                       NULL);
  st_widget_add_style_class_name (ST_WIDGET (self), "screen-sharing-indicator");

  box = CLUTTER_ACTOR (st_box_layout_new ());
  clutter_actor_add_child (CLUTTER_ACTOR (self), box);
  clutter_actor_add_child (box, g_object_new (ST_TYPE_ICON, "icon-name", "screen-shared-symbolic", NULL));
  clutter_actor_add_child (box, g_object_new (ST_TYPE_ICON, "icon-name", "screencast-stop-symbolic", NULL));

  if (controller)
    g_signal_connect_object (controller, "new-handle", G_CALLBACK (on_sharing_new_handle), self, 0);

  clutter_actor_hide (CLUTTER_ACTOR (self));
  sharing_sync (self);

  gesture = press_gesture_new ();
  g_signal_connect_object (gesture, "recognize", G_CALLBACK (on_sharing_click),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), gesture);

  return self;
}

/* Recording indicator (privacy) */

struct _ShellRemoteAccessIndicator
{
  ShellSystemIndicator parent_instance;

  StIcon *indicator;
  GPtrArray *handles;
  gboolean screencast_in_progress;
};

enum
{
  RA_PROP_0,
  RA_PROP_SCREENCAST_IN_PROGRESS,
  RA_N_PROPS
};

static GParamSpec *ra_props[RA_N_PROPS];

G_DEFINE_FINAL_TYPE (ShellRemoteAccessIndicator, shell_remote_access_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
remote_access_sync (ShellRemoteAccessIndicator *self)
{
  gboolean recording;

  if (!self->indicator)
    return;

  /* The screenshot UI's own screencast has its own top bar button */
  if (self->screencast_in_progress)
    recording = self->handles->len > 1;
  else
    recording = self->handles->len > 0;

  shell_actor_set_visible (CLUTTER_ACTOR (self->indicator), recording);
}

static void
on_recording_handle_stopped (MetaRemoteAccessHandle     *handle,
                             ShellRemoteAccessIndicator *self)
{
  g_signal_handlers_disconnect_by_data (handle, self);
  g_ptr_array_remove (self->handles, handle);
  remote_access_sync (self);
}

static void
on_recording_new_handle (MetaRemoteAccessController *controller,
                         MetaRemoteAccessHandle     *handle,
                         ShellRemoteAccessIndicator *self)
{
  if (!handle_is_recording (handle))
    return;

  g_ptr_array_add (self->handles, g_object_ref (handle));
  g_signal_connect_object (handle, "stopped", G_CALLBACK (on_recording_handle_stopped), self, 0);
  remote_access_sync (self);
}

static void
shell_remote_access_indicator_dispose (GObject *object)
{
  ShellRemoteAccessIndicator *self = SHELL_REMOTE_ACCESS_INDICATOR (object);

  if (self->handles)
    {
      for (guint i = 0; i < self->handles->len; i++)
        g_signal_handlers_disconnect_by_data (self->handles->pdata[i], self);
      g_clear_pointer (&self->handles, g_ptr_array_unref);
    }

  G_OBJECT_CLASS (shell_remote_access_indicator_parent_class)->dispose (object);
}

static void
shell_remote_access_indicator_set_property (GObject      *object,
                                            guint         prop_id,
                                            const GValue *value,
                                            GParamSpec   *pspec)
{
  ShellRemoteAccessIndicator *self = SHELL_REMOTE_ACCESS_INDICATOR (object);

  switch (prop_id)
    {
    case RA_PROP_SCREENCAST_IN_PROGRESS:
      if (self->screencast_in_progress == g_value_get_boolean (value))
        return;
      self->screencast_in_progress = g_value_get_boolean (value);
      remote_access_sync (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_remote_access_indicator_get_property (GObject    *object,
                                            guint       prop_id,
                                            GValue     *value,
                                            GParamSpec *pspec)
{
  switch (prop_id)
    {
    case RA_PROP_SCREENCAST_IN_PROGRESS:
      g_value_set_boolean (value, SHELL_REMOTE_ACCESS_INDICATOR (object)->screencast_in_progress);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_remote_access_indicator_class_init (ShellRemoteAccessIndicatorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_remote_access_indicator_dispose;
  object_class->set_property = shell_remote_access_indicator_set_property;
  object_class->get_property = shell_remote_access_indicator_get_property;

  /**
   * ShellRemoteAccessIndicator:screencast-in-progress:
   *
   * Whether the screenshot UI is recording; that recording alone doesn't
   * show this indicator.
   */
  ra_props[RA_PROP_SCREENCAST_IN_PROGRESS] =
    g_param_spec_boolean ("screencast-in-progress", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, RA_N_PROPS, ra_props);
}

static void
shell_remote_access_indicator_init (ShellRemoteAccessIndicator *self)
{
  self->handles = g_ptr_array_new_with_free_func (g_object_unref);
}

ShellRemoteAccessIndicator *
shell_remote_access_indicator_new (void)
{
  ShellRemoteAccessIndicator *self = g_object_new (SHELL_TYPE_REMOTE_ACCESS_INDICATOR, NULL);
  MetaRemoteAccessController *controller = get_controller ();

  if (!controller)
    return self;

  self->indicator = shell_system_indicator_add_indicator (SHELL_SYSTEM_INDICATOR (self));
  st_icon_set_icon_name (self->indicator, "media-record-symbolic");
  st_widget_add_style_class_name (ST_WIDGET (self->indicator), "privacy-indicator");

  g_signal_connect_object (controller, "new-handle", G_CALLBACK (on_recording_new_handle), self, 0);
  remote_access_sync (self);

  return self;
}
