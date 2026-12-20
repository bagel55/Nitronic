/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellLoginDialog: the login screen. A list of users (or a user name
 * entry), the authentication prompt, the banner, the logo, and the login
 * options and accessibility buttons; timed login; and the "Session
 * Already Running" flow. Replaces js/gdm/loginDialog.js and js/gdm/util.js.
 */

#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <act/act.h>
#include <gdm/gdm-sessions.h>
#include <meta/compositor.h>
#include <meta/meta-later.h>

#include "shell-auth-devices.h"
#include "shell-auth-prompt.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-lock-dialogs.h"
#include "shell-login-manager.h"
#include "shell-monitor-constraint.h"
#include "shell-notification.h"
#include "shell-panel-indicators.h"
#include "shell-popup-menu.h"
#include "shell-quick-settings.h"
#include "shell-switcher-popup.h"
#include "shell-user-widgets.h"
#include "shell-util.h"

#define FADE_ANIMATION_TIME 250
#define SCROLL_ANIMATION_TIME 500
#define AUTH_PROMPT_VERTICAL_CENTER_OFFSET 50
#define TIMED_LOGIN_IDLE_THRESHOLD 5.0
#define CONFLICTING_SESSION_DIALOG_TIMEOUT 60
#define CLONE_FADE_ANIMATION_TIME 250
#define N_A11Y_MENU_COLUMNS 2
/* The distribution logo at the bottom; unbounded it can be huge
 * (https://gitlab.gnome.org/GNOME/gnome-shell/issues/2591) */
#define LOGO_ICON_HEIGHT 48

#define BANNER_MESSAGE_KEY "banner-message-enable"
#define BANNER_MESSAGE_SOURCE_KEY "banner-message-source"
#define BANNER_MESSAGE_TEXT_KEY "banner-message-text"
#define BANNER_MESSAGE_PATH_KEY "banner-message-path"
#define LOGO_KEY "logo"
#define DISABLE_USER_LIST_KEY "disable-user-list"

#define PRIMARY_LOGIN_METHOD_SECTION_NAME _("Login Options")
#define SESSION_TYPE_SECTION_NAME _("Session Type")

static ShellHold *
timed_indicator_hold (ClutterActor *indicator,
                      double        time,
                      guint        *timeout_id);

/* Hides @actor at once and fades a clone of it out in its place, so its
 * sibling can take the space while it seems to fade away */
static void
on_clone_faded (ClutterActor *clone,
                gboolean      finished,
                gpointer      data)
{
  ShellHold *hold = data;

  shell_ease_destroy_actor (clone, finished, NULL);
  shell_hold_release (hold);
  g_object_unref (hold);
}

static ShellHold *
clone_and_fade_out_actor (ClutterActor *actor)
{
  ShellHold *hold = shell_hold_new ();
  ClutterActor *clone;
  float x, y;

  clutter_actor_hide (actor);

  clone = clutter_clone_new (actor);
  clutter_actor_set_reactive (clone, FALSE);
  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), clone);
  clutter_actor_get_transformed_position (actor, &x, &y);
  clutter_actor_set_position (clone, x, y);

  shell_ease_opacity (clone, 0, CLONE_FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_clone_faded, g_object_ref (hold));
  return hold;
}

/* User list */

#define SHELL_TYPE_USER_LIST_ITEM (shell_user_list_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellUserListItem, shell_user_list_item, SHELL, USER_LIST_ITEM, StButton)

struct _ShellUserListItem
{
  StButton parent_instance;
  ActUser *user;
  ClutterActor *timed_login_indicator;
  guint timed_login_timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellUserListItem, shell_user_list_item, ST_TYPE_BUTTON)

enum { ITEM_ACTIVATE, N_ITEM_SIGNALS };
static guint item_signals[N_ITEM_SIGNALS];

static void
user_list_item_update_logged_in (ShellUserListItem *self)
{
  if (act_user_is_logged_in (self->user))
    st_widget_add_style_pseudo_class (ST_WIDGET (self), "logged-in");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self), "logged-in");
}

static void
on_item_hover (ShellUserListItem *self)
{
  shell_util_set_item_selected (ST_WIDGET (self), st_widget_get_hover (ST_WIDGET (self)));
}

static void
shell_user_list_item_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_user_list_item_parent_class)->key_focus_in (actor);
  shell_util_set_item_selected (ST_WIDGET (actor), TRUE);
}

static void
shell_user_list_item_key_focus_out (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_user_list_item_parent_class)->key_focus_out (actor);
  shell_util_set_item_selected (ST_WIDGET (actor), FALSE);
}

static void
shell_user_list_item_clicked (StButton *button,
                              int       mouse_button)
{
  g_signal_emit (button, item_signals[ITEM_ACTIVATE], 0);
}

static void
user_list_item_hide_timed_login_indicator (ShellUserListItem *self)
{
  g_clear_handle_id (&self->timed_login_timeout_id, g_source_remove);
  clutter_actor_hide (self->timed_login_indicator);
  clutter_actor_set_scale (self->timed_login_indicator, 0, 1);
}

static ShellHold *
user_list_item_show_timed_login_indicator (ShellUserListItem *self,
                                           double             time)
{
  user_list_item_hide_timed_login_indicator (self);
  clutter_actor_show (self->timed_login_indicator);
  return timed_indicator_hold (self->timed_login_indicator, time, &self->timed_login_timeout_id);
}

static void
shell_user_list_item_dispose (GObject *object)
{
  ShellUserListItem *self = SHELL_USER_LIST_ITEM (object);

  g_clear_handle_id (&self->timed_login_timeout_id, g_source_remove);
  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);
  G_OBJECT_CLASS (shell_user_list_item_parent_class)->dispose (object);
}

static void
shell_user_list_item_class_init (ShellUserListItemClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = shell_user_list_item_dispose;
  actor_class->key_focus_in = shell_user_list_item_key_focus_in;
  actor_class->key_focus_out = shell_user_list_item_key_focus_out;
  ST_BUTTON_CLASS (klass)->clicked = shell_user_list_item_clicked;

  item_signals[ITEM_ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_user_list_item_init (ShellUserListItem *self)
{
}

static ShellUserListItem *
user_list_item_new (ActUser *user)
{
  ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE, NULL);
  ShellUserListItem *self = g_object_new (SHELL_TYPE_USER_LIST_ITEM,
                                          "style-class", "login-dialog-user-list-item",
                                          "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                          "can-focus", TRUE, "x-expand", TRUE,
                                          "child", box, "reactive", TRUE, NULL);
  ClutterActor *widget;

  self->user = g_object_ref (user);
  g_signal_connect_swapped (user, "changed", G_CALLBACK (user_list_item_update_logged_in), self);
  g_signal_connect (self, "notify::hover", G_CALLBACK (on_item_hover), NULL);

  widget = CLUTTER_ACTOR (shell_user_widget_new (G_OBJECT (user), CLUTTER_ORIENTATION_HORIZONTAL));
  clutter_actor_add_child (box, widget);
  g_object_bind_property (widget, "label-actor", self, "label-actor", G_BINDING_SYNC_CREATE);

  self->timed_login_indicator = g_object_new (ST_TYPE_BIN,
                                              "style-class", "login-dialog-timed-login-indicator",
                                              "scale-x", 0.0, "visible", FALSE, NULL);
  clutter_actor_add_child (box, self->timed_login_indicator);

  user_list_item_update_logged_in (self);
  return self;
}

#define SHELL_TYPE_USER_LIST (shell_user_list_get_type ())
G_DECLARE_FINAL_TYPE (ShellUserList, shell_user_list, SHELL, USER_LIST, StScrollView)

struct _ShellUserList
{
  StScrollView parent_instance;
  ClutterActor *box;
  GHashTable *items;  /* user name -> item */
};

G_DEFINE_FINAL_TYPE (ShellUserList, shell_user_list, ST_TYPE_SCROLL_VIEW)

enum { LIST_ACTIVATE, LIST_ITEM_ADDED, N_LIST_SIGNALS };
static guint list_signals[N_LIST_SIGNALS];

static void user_list_move_focus_to_items (ShellUserList *self);

static gboolean
move_focus_later (gpointer data)
{
  user_list_move_focus_to_items (data);
  return G_SOURCE_REMOVE;
}

static void
user_list_move_focus_to_items (ShellUserList *self)
{
  if (g_hash_table_size (self->items) == 0)
    return;
  if (clutter_stage_get_key_focus (shell_global_get_stage (shell_global_get ())) != CLUTTER_ACTOR (self))
    return;

  if (!st_widget_navigate_focus (ST_WIDGET (self), NULL, ST_DIR_TAB_FORWARD, FALSE))
    meta_laters_add (shell_global_get_laters (shell_global_get ()),
                     META_LATER_BEFORE_REDRAW, move_focus_later,
                     g_object_ref (self), g_object_unref);
}

static void
shell_user_list_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_user_list_parent_class)->key_focus_in (actor);
  user_list_move_focus_to_items (SHELL_USER_LIST (actor));
}

static void
shell_user_list_dispose (GObject *object)
{
  g_clear_pointer (&SHELL_USER_LIST (object)->items, g_hash_table_unref);
  G_OBJECT_CLASS (shell_user_list_parent_class)->dispose (object);
}

static void
shell_user_list_class_init (ShellUserListClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_user_list_dispose;
  CLUTTER_ACTOR_CLASS (klass)->key_focus_in = shell_user_list_key_focus_in;

  list_signals[LIST_ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_USER_LIST_ITEM);
  list_signals[LIST_ITEM_ADDED] =
    g_signal_new ("item-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_USER_LIST_ITEM);
}

static void
shell_user_list_init (ShellUserList *self)
{
  self->items = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}

static ShellUserList *
user_list_new (void)
{
  ShellUserList *self = g_object_new (SHELL_TYPE_USER_LIST,
                                      "style-class", "login-dialog-user-list-view",
                                      "x-expand", TRUE, "y-expand", TRUE, NULL);

  self->box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "style-class", "login-dialog-user-list",
                            "pseudo-class", "expanded", NULL);
  st_scroll_view_set_child (ST_SCROLL_VIEW (self), ST_SCROLLABLE (self->box));
  return self;
}

static void
user_list_update_style (ShellUserList *self,
                        gboolean       expanded)
{
  if (expanded)
    st_widget_add_style_pseudo_class (ST_WIDGET (self->box), "expanded");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self->box), "expanded");
}

static double
item_scroll_value (ShellUserList *self,
                   ClutterActor  *item)
{
  StAdjustment *adjustment = st_scroll_view_get_vadjustment (ST_SCROLL_VIEW (self));
  ClutterActorBox box;
  double step, page;

  clutter_actor_get_allocation_box (item, &box);
  g_object_get (adjustment, "step-increment", &step, "page-size", &page, NULL);
  return (box.y1 + step / 2.0) - page / 2.0;
}

static void
user_list_scroll_to_item (ShellUserList *self,
                          ClutterActor  *item)
{
  shell_ease_adjustment (st_scroll_view_get_vadjustment (ST_SCROLL_VIEW (self)),
                         item_scroll_value (self, item), SCROLL_ANIMATION_TIME,
                         CLUTTER_EASE_OUT_QUAD);
}

static void
user_list_jump_to_item (ShellUserList *self,
                        ClutterActor  *item)
{
  st_adjustment_set_value (st_scroll_view_get_vadjustment (ST_SCROLL_VIEW (self)),
                           item_scroll_value (self, item));
}

static ShellUserListItem *
user_list_get_item (ShellUserList *self,
                    const char    *user_name)
{
  return g_hash_table_lookup (self->items, user_name);
}

static void
on_user_item_activate (ShellUserListItem *item,
                       ShellUserList     *self)
{
  g_signal_emit (self, list_signals[LIST_ACTIVATE], 0, item);
}

static void
on_user_item_focus (ShellUserListItem *item,
                    ShellUserList     *self)
{
  /* Keep the focused item front-and-center */
  user_list_scroll_to_item (self, CLUTTER_ACTOR (item));
}

static void
user_list_remove_user (ShellUserList *self,
                       ActUser       *user)
{
  const char *name;
  ClutterActor *item;

  if (!act_user_is_loaded (user))
    return;
  name = act_user_get_user_name (user);
  if (!name)
    return;
  item = g_hash_table_lookup (self->items, name);
  if (!item)
    return;

  g_hash_table_remove (self->items, name);
  clutter_actor_destroy (item);
}

static void
user_list_add_user (ShellUserList *self,
                    ActUser       *user)
{
  ShellUserListItem *item;
  const char *name;

  if (!act_user_is_loaded (user) || act_user_is_system_account (user) ||
      act_user_get_locked (user))
    return;

  name = act_user_get_user_name (user);
  if (!name || !*name)
    return;

  user_list_remove_user (self, user);

  item = user_list_item_new (user);
  clutter_actor_add_child (self->box, CLUTTER_ACTOR (item));
  g_hash_table_insert (self->items, g_strdup (name), item);

  g_signal_connect_object (item, "activate", G_CALLBACK (on_user_item_activate), self, 0);
  g_signal_connect_object (item, "key-focus-in", G_CALLBACK (on_user_item_focus), self, 0);

  user_list_move_focus_to_items (self);
  g_signal_emit (self, list_signals[LIST_ITEM_ADDED], 0, item);
}

static gboolean
user_list_contains (ShellUserList *self,
                    ActUser       *user)
{
  const char *name = act_user_get_user_name (user);

  /* A user whose proxy lost its properties (accounts-daemon restarting) */
  return name != NULL && g_hash_table_contains (self->items, name);
}

/* Accessibility menu button */

static void
on_a11y_menu_open (ShellPopupMenuBase *menu,
                   gboolean            open,
                   ClutterActor       *button)
{
  if (open)
    st_widget_add_style_pseudo_class (ST_WIDGET (button), "active");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (button), "active");
}

static void
on_a11y_clicked (StButton           *button,
                 int                 mouse_button,
                 ShellPopupMenuBase *menu)
{
  shell_popup_menu_base_toggle (menu);
}

static void
on_a11y_destroy (ClutterActor       *button,
                 ShellPopupMenuBase *menu)
{
  shell_popup_menu_base_destroy (menu);
}

static ClutterActor *
a11y_menu_button_new (void)
{
  ClutterActor *button = g_object_new (ST_TYPE_BUTTON,
                                       "style-class", "login-dialog-button a11y-button",
                                       "icon-name", "org.gnome.Settings-accessibility-symbolic",
                                       "accessible-name", _("Accessibility"),
                                       "accessible-role", ATK_ROLE_MENU,
                                       "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                       "can-focus", TRUE, NULL);
  ShellQuickSettingsMenu *menu = shell_quick_settings_menu_new (button, N_A11Y_MENU_COLUMNS);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (menu);
  ShellPopupMenuManager *manager;
  ClutterActor *menu_actor = shell_popup_menu_base_get_actor (base);

  g_object_ref_sink (menu);
  shell_accessibility_add_toggles (menu, 1);

  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                           menu_actor);
  clutter_actor_hide (menu_actor);

  g_signal_connect_object (menu, "open-state-changed", G_CALLBACK (on_a11y_menu_open), button, 0);
  st_focus_manager_add_group (st_focus_manager_get_for_stage (shell_global_get_stage (shell_global_get ())),
                              ST_WIDGET (menu_actor));

  manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_NONE);
  shell_popup_menu_manager_add_menu (manager, base, -1);
  g_object_set_data_full (G_OBJECT (button), "shell-menu-manager", manager, g_object_unref);
  g_object_set_data_full (G_OBJECT (button), "shell-menu", menu, g_object_unref);

  g_signal_connect (button, "clicked", G_CALLBACK (on_a11y_clicked), base);
  g_signal_connect (button, "destroy", G_CALLBACK (on_a11y_destroy), base);
  return button;
}

/* Timed login indicators (the user list item's and the prompt's) */

typedef struct
{
  ClutterActor *indicator;
  ShellHold *hold;
  gint64 start;
  double time;
  guint *timeout_id;
} IndicatorTick;

static gboolean
indicator_tick (gpointer data)
{
  IndicatorTick *t = data;
  double elapsed = (g_get_monotonic_time () - t->start) / (double) G_USEC_PER_SEC;

  clutter_actor_set_scale (t->indicator, elapsed / t->time, 1);
  if (elapsed >= t->time)
    {
      *t->timeout_id = 0;
      shell_hold_release (t->hold);
      return G_SOURCE_REMOVE;
    }
  return G_SOURCE_CONTINUE;
}

static void
indicator_tick_free (gpointer data)
{
  IndicatorTick *t = data;

  g_object_unref (t->hold);
  g_free (t);
}

static ShellHold *
timed_indicator_hold (ClutterActor *indicator,
                      double        time,
                      guint        *timeout_id)
{
  IndicatorTick *t = g_new0 (IndicatorTick, 1);

  t->indicator = indicator;
  t->hold = shell_hold_new ();
  t->start = g_get_monotonic_time ();
  t->time = time;
  t->timeout_id = timeout_id;
  *timeout_id = g_timeout_add_full (G_PRIORITY_DEFAULT, 33, indicator_tick, t, indicator_tick_free);
  g_source_set_name_by_id (*timeout_id, "[nitronic-shell] timed login indicator");
  return g_object_ref (t->hold);
}

/* The dialog */

struct _ShellLoginDialog
{
  StWidget parent_instance;

  ActUserManager *user_manager;
  GdmClient *client;
  GdmGreeter *greeter;
  GSettings *settings;
  StTextureCache *texture_cache;

  ClutterActor *user_selection_box;
  ShellUserList *user_list;
  ShellAuthPrompt *auth_prompt;
  ClutterActor *not_listed_button;
  ClutterActor *banner_view;
  ClutterActor *banner_label;
  ClutterActor *bottom_button_group;
  ShellAuthMenuButton *auth_menu_button;
  ClutterActor *a11y_menu_button;
  ClutterActor *logo_bin;
  guint logo_scale_update_id;

  GFile *logo_file;
  GFile *banner_message_file;
  GFileMonitor *banner_message_monitor;
  GCancellable *cancellable;

  int disable_user_list;  /* -1 until known, which counts as FALSE */
  gboolean user_list_loaded;

  ShellRealmManager *realm_manager;
  GDBusProxy *greeter_session;
  ActUser *user;
  gulong next_signal_id;
  JsonObject *selected_auth_mechanism;

  /* Timed login */
  ShellBatch *timed_login_batch;
  ShellHold *timed_login_user_list_hold;
  guint timed_login_idle_timeout_id;
  ShellHold *timed_login_idle_hold;  /* released by that timeout */
  ShellHold *timed_login_countdown_hold;  /* the running countdown's, released when a new run starts */
  char *timed_login_user;
  int timed_login_delay;
  gboolean timed_login_first_run;
  ClutterActor *timed_login_item;
  double timed_login_animation_time;
  gboolean timed_login_watching;

  ShellNotification *conflicting_session_notification;
  GPtrArray *opacity_bindings;
  ClutterGrab *grab;
};

G_DEFINE_FINAL_TYPE (ShellLoginDialog, shell_login_dialog, ST_TYPE_WIDGET)

enum { FAILED, WAKE_UP_SCREEN, N_SIGNALS };
static guint signals[N_SIGNALS];

static void show_prompt (ShellLoginDialog *self);
static void hide_user_list_ask_for_username_and_begin_verification (ShellLoginDialog *self);

/* Allocation */

static void
banner_allocation (ShellLoginDialog *self,
                   const ClutterActorBox *dialog_box,
                   ClutterActorBox *box)
{
  float nat_w, nat_h;
  float center_x = dialog_box->x1 + (dialog_box->x2 - dialog_box->x1) / 2;

  clutter_actor_get_preferred_size (self->banner_view, NULL, NULL, &nat_w, &nat_h);
  box->x1 = floorf (center_x - nat_w / 2);
  box->y1 = dialog_box->y1 + clutter_actor_get_height (shell_layout_manager_get_panel_box (shell_layout_manager_get_default ()));
  box->x2 = box->x1 + nat_w;
  box->y2 = box->y1 + nat_h;
}

static void
logo_allocation (ShellLoginDialog *self,
                 const ClutterActorBox *dialog_box,
                 ClutterActorBox *box)
{
  float nat_w, nat_h;
  float center_x = dialog_box->x1 + (dialog_box->x2 - dialog_box->x1) / 2;

  clutter_actor_get_preferred_size (self->logo_bin, NULL, NULL, &nat_w, &nat_h);
  box->x1 = floorf (center_x - nat_w / 2);
  box->y1 = dialog_box->y2 - nat_h;
  box->x2 = box->x1 + nat_w;
  box->y2 = box->y1 + nat_h;
}

static void
bottom_group_allocation (ShellLoginDialog *self,
                         const ClutterActorBox *dialog_box,
                         ClutterActorBox *box)
{
  float nat_w, nat_h;

  clutter_actor_get_preferred_size (self->bottom_button_group, NULL, NULL, &nat_w, &nat_h);
  if (shell_util_is_rtl (CLUTTER_ACTOR (self)))
    box->x1 = dialog_box->x1;
  else
    box->x1 = dialog_box->x2 - nat_w;
  box->y1 = dialog_box->y2 - nat_h;
  box->x2 = box->x1 + nat_w;
  box->y2 = box->y1 + nat_h;
}

static void
center_allocation (const ClutterActorBox *dialog_box,
                   ClutterActor          *actor,
                   float                  offset_y,
                   ClutterActorBox       *box)
{
  float nat_w, nat_h;
  float center_x = dialog_box->x1 + (dialog_box->x2 - dialog_box->x1) / 2;
  float center_y = dialog_box->y1 + (dialog_box->y2 - dialog_box->y1) / 2;

  clutter_actor_get_preferred_size (actor, NULL, NULL, &nat_w, &nat_h);
  nat_w = MIN (nat_w, dialog_box->x2 - dialog_box->x1);
  nat_h = MIN (nat_h, dialog_box->y2 - dialog_box->y1);

  box->x1 = floorf (center_x - nat_w / 2);
  box->y1 = floorf (center_y - nat_h / 2) + offset_y;
  box->x2 = box->x1 + nat_w;
  box->y2 = box->y1 + nat_h;
}

static void
shell_login_dialog_allocate (ClutterActor          *actor,
                             const ClutterActorBox *allocation)
{
  ShellLoginDialog *self = SHELL_LOGIN_DIALOG (actor);
  ClutterActorBox dialog_box, banner, prompt, users, logo, bottom;
  gboolean have_banner, have_prompt, have_users, have_logo, have_bottom;
  float dialog_w, dialog_h, banner_h = 0, prompt_w = 0, users_h = 0, logo_h = 0;

  clutter_actor_set_allocation (actor, allocation);
  st_theme_node_get_content_box (st_widget_get_theme_node (ST_WIDGET (self)), allocation, &dialog_box);
  dialog_w = dialog_box.x2 - dialog_box.x1;
  dialog_h = dialog_box.y2 - dialog_box.y1;

  /* What space the children want */
  if ((have_banner = clutter_actor_is_visible (self->banner_view)))
    {
      banner_allocation (self, &dialog_box, &banner);
      banner_h = banner.y2 - banner.y1;
    }
  if ((have_prompt = clutter_actor_is_visible (CLUTTER_ACTOR (self->auth_prompt))))
    {
      center_allocation (&dialog_box, CLUTTER_ACTOR (self->auth_prompt),
                         AUTH_PROMPT_VERTICAL_CENTER_OFFSET, &prompt);
      prompt_w = prompt.x2 - prompt.x1;
    }
  if ((have_users = clutter_actor_is_visible (self->user_selection_box)))
    {
      center_allocation (&dialog_box, self->user_selection_box, 0, &users);
      users_h = users.y2 - users.y1;
    }
  if ((have_logo = clutter_actor_is_visible (self->logo_bin)))
    {
      logo_allocation (self, &dialog_box, &logo);
      logo_h = logo.y2 - logo.y1;
    }
  if ((have_bottom = clutter_actor_is_visible (self->bottom_button_group)))
    bottom_group_allocation (self, &dialog_box, &bottom);

  /* Then whether a different layout is needed, or what is left over */
  if (have_banner)
    {
      float banner_space = have_prompt ? prompt.y1 - banner.y1 : 0;
      float left_over_y = banner_space - banner_h;

      if (left_over_y > 0)
        {
          /* Shift the banner into the middle of the extra space above */
          float y_shift = floorf ((left_over_y / 2) / 2);

          banner.y1 += y_shift;
          banner.y2 += y_shift;
        }
      else
        {
          /* A wide layout: banner on one side, prompt on the other, half
           * the spare width for the banner */
          float left_over_x = dialog_w - prompt_w;
          float wide_banner_w = left_over_x / 2;
          float wide_spacing = left_over_x - wide_banner_w;

          if (prompt_w > 0 && wide_banner_w > prompt_w)
            {
              float center_x = dialog_box.x1 + dialog_w / 2;
              float center_y = dialog_box.y1 + dialog_h / 2;
              float center_gap = wide_spacing / 8;
              float wide_banner_h;

              banner.x2 = floorf (center_x - center_gap / 2);
              banner.x1 = floorf (banner.x2 - wide_banner_w);

              /* As tall as it likes, but not too close to the logo */
              clutter_actor_get_preferred_height (self->banner_view, wide_banner_w, NULL, &wide_banner_h);
              wide_banner_h = MIN (dialog_h - 3 * logo_h, wide_banner_h);
              banner.y1 = floorf (center_y - wide_banner_h / 2);
              banner.y2 = banner.y1 + wide_banner_h;

              prompt.x1 = floorf (center_x + center_gap / 2);
              prompt.x2 = prompt.x1 + prompt_w;
            }
          else
            {
              /* Narrow: limit the banner's height so it scrolls; 70% of
               * its space for it, the rest split above and below */
              float spacing = floorf (0.3 * banner_space);

              banner.y1 += floorf (spacing / 2);
              banner.y2 = banner.y1 + (banner_space - spacing);
            }
        }
    }
  else if (have_users)
    {
      /* Grow the user list to fill the space */
      float left_over_y = dialog_h - users_h - logo_h;

      if (left_over_y > 0)
        {
          float expansion = floorf (left_over_y / 2);

          users.y1 -= expansion;
          users.y2 += expansion;
        }
    }

  if (have_banner)
    clutter_actor_allocate (self->banner_view, &banner);
  if (have_prompt)
    clutter_actor_allocate (CLUTTER_ACTOR (self->auth_prompt), &prompt);
  if (have_users)
    clutter_actor_allocate (self->user_selection_box, &users);
  if (have_logo)
    clutter_actor_allocate (self->logo_bin, &logo);
  if (have_bottom)
    clutter_actor_allocate (self->bottom_button_group, &bottom);
}

/* Banner and logo */

static void
on_banner_loaded (GObject      *source,
                  GAsyncResult *res,
                  gpointer      data)
{
  g_autoptr (GError) error = NULL;
  g_autofree char *contents = NULL;
  ShellLoginDialog *self;

  if (!g_file_load_contents_finish (G_FILE (source), res, &contents, NULL, NULL, &error))
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
      self = data;
      g_autofree char *path = g_file_get_path (G_FILE (source));
      g_warning ("Login dialog: failed to read banner from %s: %s", path, error->message);
      clutter_actor_hide (self->banner_label);
      return;
    }

  self = data;
  if (contents && *contents)
    {
      st_label_set_text (ST_LABEL (self->banner_label), contents);
      clutter_actor_show (self->banner_label);
    }
  else
    {
      clutter_actor_hide (self->banner_label);
    }
}

static void
update_banner (ShellLoginDialog *self)
{
  g_autofree char *text = NULL;

  if (!g_settings_get_boolean (self->settings, BANNER_MESSAGE_KEY))
    {
      clutter_actor_hide (self->banner_label);
      return;
    }

  if (self->banner_message_file)
    {
      g_file_load_contents_async (self->banner_message_file, self->cancellable,
                                  on_banner_loaded, self);
      return;
    }

  text = g_settings_get_string (self->settings, BANNER_MESSAGE_TEXT_KEY);
  if (text && *text)
    {
      st_label_set_text (ST_LABEL (self->banner_label), text);
      clutter_actor_show (self->banner_label);
    }
  else
    {
      clutter_actor_hide (self->banner_label);
    }
}

static gboolean
update_banner_message_file (ShellLoginDialog *self)
{
  g_autofree char *source = g_settings_get_string (self->settings, BANNER_MESSAGE_SOURCE_KEY);
  g_autofree char *path = NULL;
  g_autoptr (GFile) file = NULL;

  if (g_str_equal (source, "file"))
    path = g_settings_get_string (self->settings, BANNER_MESSAGE_PATH_KEY);
  if (path && *path)
    file = g_file_new_for_path (path);

  if (!file && !self->banner_message_file)
    return FALSE;
  if (file && self->banner_message_file && g_file_equal (file, self->banner_message_file))
    return FALSE;

  if (self->banner_message_monitor)
    g_signal_handlers_disconnect_by_data (self->banner_message_monitor, self);
  g_clear_object (&self->banner_message_monitor);
  g_set_object (&self->banner_message_file, file);

  if (file)
    {
      self->banner_message_monitor = g_file_monitor_file (file, G_FILE_MONITOR_NONE, NULL, NULL);
      if (self->banner_message_monitor)
        g_signal_connect_swapped (self->banner_message_monitor, "changed",
                                  G_CALLBACK (update_banner), self);
    }
  return TRUE;
}

static void
on_banner_source_changed (ShellLoginDialog *self)
{
  if (update_banner_message_file (self))
    update_banner (self);
}

static void
fade_in_banner_view (ShellLoginDialog *self)
{
  clutter_actor_show (self->banner_view);
  shell_ease_opacity (self->banner_view, 255, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
hide_banner_view (ShellLoginDialog *self)
{
  clutter_actor_remove_all_transitions (self->banner_view);
  clutter_actor_set_opacity (self->banner_view, 0);
  clutter_actor_hide (self->banner_view);
}

static void
update_logo_texture (ShellLoginDialog *self,
                     GFile            *file)
{
  float resource_scale;
  int scale_factor;

  if (self->logo_file && file && !g_file_equal (self->logo_file, file))
    return;

  clutter_actor_destroy_all_children (self->logo_bin);
  if (!self->logo_file)
    return;

  resource_scale = clutter_actor_get_resource_scale (self->logo_bin);
  scale_factor = shell_global_get_scale_factor (shell_global_get ());
  clutter_actor_add_child (self->logo_bin,
                           st_texture_cache_load_file_async (self->texture_cache, self->logo_file,
                                                             -1, LOGO_ICON_HEIGHT, scale_factor,
                                                             resource_scale));
}

static void
on_texture_file_changed (StTextureCache   *cache,
                         GFile            *file,
                         ShellLoginDialog *self)
{
  update_logo_texture (self, file);
}

static void
update_logo (ShellLoginDialog *self)
{
  g_autofree char *path = g_settings_get_string (self->settings, LOGO_KEY);

  g_clear_object (&self->logo_file);
  if (path && *path)
    self->logo_file = g_file_new_for_path (path);
  update_logo_texture (self, self->logo_file);
}

static gboolean
update_logo_for_scale (gpointer data)
{
  ShellLoginDialog *self = data;

  self->logo_scale_update_id = 0;
  /* Disposed while it waited (dispose can't remove a func its frame has
   * already taken off the list): the texture cache is gone with it */
  if (self->texture_cache)
    update_logo_texture (self, self->logo_file);
  return G_SOURCE_REMOVE;
}

/* The new scale is reported inside the frame's layout, where a logo swapped
 * in would have no allocation (as StIcon, st-icon.c): reload before the next
 * frame's layout, and schedule that frame on the stage, since a redraw
 * queued now may schedule nothing. The func holds a ref on the dialog. */
static void
on_logo_scale_changed (ShellLoginDialog *self)
{
  ClutterActor *stage = clutter_actor_get_stage (self->logo_bin);

  if (self->logo_scale_update_id == 0)
    self->logo_scale_update_id =
      clutter_threads_add_repaint_func (CLUTTER_REPAINT_FLAGS_PRE_PAINT,
                                        update_logo_for_scale,
                                        g_object_ref (self), g_object_unref);
  if (stage)
    clutter_stage_schedule_update (CLUTTER_STAGE (stage));
}

/* Sessions and mechanisms in the login options */

static JsonObject *
section_criteria (const char *section)
{
  JsonObject *criteria = json_object_new ();

  json_object_set_string_member (criteria, "sectionName", section);
  return criteria;
}

static int
compare_sessions (gconstpointer a,
                  gconstpointer b)
{
  return g_utf8_collate (json_object_get_string_member (*(JsonObject **) a, "name"),
                         json_object_get_string_member (*(JsonObject **) b, "name"));
}

static void
update_sessions (ShellLoginDialog *self)
{
  g_autoptr (JsonObject) criteria = section_criteria (SESSION_TYPE_SECTION_NAME);
  g_auto (GStrv) ids = NULL;
  g_autoptr (GPtrArray) sessions = NULL;

  shell_auth_menu_button_clear_items (self->auth_menu_button, criteria);

  /* A logged in user can't pick another session */
  if (self->user && act_user_is_loaded (self->user) && act_user_is_logged_in (self->user))
    return;

  ids = gdm_get_session_ids ();
  if (!ids || g_strv_length (ids) == 1)
    return;

  sessions = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);
  for (int i = 0; ids[i]; i++)
    {
      g_autofree char *name = gdm_get_session_name_and_description (ids[i], NULL);
      JsonObject *item = json_object_new ();

      json_object_set_string_member (item, "sectionName", SESSION_TYPE_SECTION_NAME);
      json_object_set_string_member (item, "name", name ? name : ids[i]);
      json_object_set_string_member (item, "id", ids[i]);
      g_ptr_array_add (sessions, item);
    }
  g_ptr_array_sort (sessions, compare_sessions);

  for (guint i = 0; i < sessions->len; i++)
    shell_auth_menu_button_add_item (self->auth_menu_button, sessions->pdata[i]);
}

static void
select_auth_mechanism (ShellLoginDialog *self,
                       JsonObject       *mechanism)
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
}

static void
on_greeter_call_done (GObject      *source,
                      GAsyncResult *res,
                      gpointer      data)
{
  g_autoptr (GError) error = NULL;
  const char *what = data;
  gboolean ok = TRUE;

  if (g_str_equal (what, "select-session"))
    ok = gdm_greeter_call_select_session_finish (GDM_GREETER (source), res, &error);
  else if (g_str_equal (what, "start-session"))
    ok = gdm_greeter_call_start_session_when_ready_finish (GDM_GREETER (source), res, &error);
  else if (g_str_equal (what, "auto-login"))
    ok = gdm_greeter_call_begin_auto_login_finish (GDM_GREETER (source), res, &error);
  else if (g_str_equal (what, "stop-conflicting"))
    ok = gdm_greeter_call_stop_conflicting_session_finish (GDM_GREETER (source), res, &error);

  if (!ok)
    g_warning ("Login dialog: display manager call failed: %s", error->message);
}

static void
on_active_item_changed (ShellAuthMenuButton *button,
                        const char          *section,
                        ShellLoginDialog    *self)
{
  g_autoptr (JsonObject) criteria = section_criteria (section);
  g_autoptr (JsonObject) item = shell_auth_menu_button_get_active_item (button, criteria);

  if (!item)
    return;

  if (g_strcmp0 (section, PRIMARY_LOGIN_METHOD_SECTION_NAME) == 0)
    select_auth_mechanism (self, item);
  else if (g_strcmp0 (section, SESSION_TYPE_SECTION_NAME) == 0 && self->greeter)
    gdm_greeter_call_select_session (self->greeter,
                                     shell_auth_mechanism_get_string (item, "id"),
                                     NULL, on_greeter_call_done, (gpointer) "select-session");

  shell_auth_menu_button_close_menu (button);
}

static void
on_mechanisms_changed (ShellAuthPrompt  *prompt,
                       JsonArray        *mechanisms,
                       JsonObject       *selected,
                       ShellLoginDialog *self)
{
  g_autoptr (JsonObject) criteria = section_criteria (PRIMARY_LOGIN_METHOD_SECTION_NAME);

  shell_auth_menu_button_clear_items (self->auth_menu_button, criteria);

  if (json_array_get_length (mechanisms) == 0)
    return;

  for (guint i = 0; i < json_array_get_length (mechanisms); i++)
    {
      JsonObject *m = json_array_get_object_element (mechanisms, i);
      g_autoptr (JsonObject) item = NULL;
      g_autoptr (GList) members = NULL;

      if (!shell_auth_mechanism_get_boolean (m, "selectable"))
        continue;

      item = json_object_new ();
      json_object_set_string_member (item, "sectionName", PRIMARY_LOGIN_METHOD_SECTION_NAME);
      members = json_object_get_members (m);
      for (GList *l = members; l; l = l->next)
        json_object_set_member (item, l->data, json_node_copy (json_object_get_member (m, l->data)));
      shell_auth_menu_button_add_item (self->auth_menu_button, item);
    }

  if (json_object_get_size (selected) > 0)
    shell_auth_menu_button_set_active_item (self->auth_menu_button, selected);
}

static void
on_default_session_changed (GdmGreeter       *greeter,
                            const char       *session_id,
                            ShellLoginDialog *self)
{
  g_autoptr (JsonObject) criteria = section_criteria (SESSION_TYPE_SECTION_NAME);

  json_object_set_string_member (criteria, "id", session_id);
  shell_auth_menu_button_set_active_item (self->auth_menu_button, criteria);
}

/* The user list */

static void
update_cancel_button (ShellLoginDialog *self)
{
  /* No way back while asking for a user name with the list disabled */
  gboolean visible =
    !(shell_auth_prompt_get_verification_status (self->auth_prompt) == SHELL_AUTH_PROMPT_NOT_VERIFYING &&
      self->disable_user_list == TRUE);

  shell_actor_set_visible (CLUTTER_ACTOR (shell_auth_prompt_get_cancel_button (self->auth_prompt)),
                           visible);
}

static void
update_disable_user_list (ShellLoginDialog *self)
{
  gboolean disable = g_settings_get_boolean (self->settings, DISABLE_USER_LIST_KEY);

  /* No list without users */
  if (self->user_list_loaded && g_hash_table_size (self->user_list->items) == 0)
    disable = TRUE;

  if (disable == self->disable_user_list)
    return;

  self->disable_user_list = disable;

  if (shell_auth_prompt_get_verification_status (self->auth_prompt) == SHELL_AUTH_PROMPT_NOT_VERIFYING)
    shell_auth_prompt_reset (self->auth_prompt, FALSE, FALSE);

  if (self->disable_user_list == TRUE && self->timed_login_user_list_hold)
    shell_hold_release (self->timed_login_user_list_hold);
}

static void
on_user_added (ActUserManager   *manager,
               ActUser          *user,
               ShellLoginDialog *self)
{
  user_list_add_user (self->user_list, user);
  update_disable_user_list (self);
}

static void
on_user_removed (ActUserManager   *manager,
                 ActUser          *user,
                 ShellLoginDialog *self)
{
  user_list_remove_user (self->user_list, user);
  update_disable_user_list (self);
}

static void
on_user_changed (ActUserManager   *manager,
                 ActUser          *user,
                 ShellLoginDialog *self)
{
  gboolean contains = user_list_contains (self->user_list, user);

  if (contains && act_user_get_locked (user))
    user_list_remove_user (self->user_list, user);
  else if (!contains && !act_user_get_locked (user))
    user_list_add_user (self->user_list, user);
  update_disable_user_list (self);
}

static void
load_user_list (ShellLoginDialog *self)
{
  GSList *users;

  if (self->user_list_loaded)
    return;
  self->user_list_loaded = TRUE;

  users = act_user_manager_list_users (self->user_manager);
  for (GSList *l = users; l; l = l->next)
    user_list_add_user (self->user_list, l->data);
  g_slist_free (users);

  update_disable_user_list (self);

  g_signal_connect (self->user_manager, "user-added", G_CALLBACK (on_user_added), self);
  g_signal_connect (self->user_manager, "user-removed", G_CALLBACK (on_user_removed), self);
  g_signal_connect (self->user_manager, "user-changed", G_CALLBACK (on_user_changed), self);
}

static void
load_user_list_idle (gpointer data)
{
  load_user_list (data);
  g_object_unref (data);
}

static void
on_user_manager_loaded (ActUserManager   *manager,
                        GParamSpec       *pspec,
                        ShellLoginDialog *self)
{
  gboolean loaded;

  g_object_get (manager, "is-loaded", &loaded, NULL);
  if (!loaded)
    return;

  g_signal_handlers_disconnect_by_func (manager, on_user_manager_loaded, self);
  load_user_list (self);
}

static void
ensure_user_list_loaded (ShellLoginDialog *self)
{
  gboolean loaded;

  g_object_get (self->user_manager, "is-loaded", &loaded, NULL);
  if (!loaded)
    {
      g_signal_connect (self->user_manager, "notify::is-loaded",
                        G_CALLBACK (on_user_manager_loaded), self);
      return;
    }

  g_source_set_name_by_id (g_idle_add_once (load_user_list_idle, g_object_ref (self)),
                           "[nitronic-shell] load user list");
}

static void
set_user_list_expanded (ShellLoginDialog *self,
                        gboolean          expanded)
{
  user_list_update_style (self->user_list, expanded);
  shell_actor_set_visible (self->user_selection_box, expanded);
}

static void
hide_user_list (ShellLoginDialog *self)
{
  set_user_list_expanded (self, FALSE);
  if (clutter_actor_is_visible (self->user_selection_box))
    g_object_unref (clone_and_fade_out_actor (self->user_selection_box));
}

static void
show_user_list (ShellLoginDialog *self)
{
  ensure_user_list_loaded (self);
  clutter_actor_hide (CLUTTER_ACTOR (self->auth_prompt));
  hide_banner_view (self);
  shell_auth_menu_button_update_visibility (self->auth_menu_button, FALSE);
  set_user_list_expanded (self, TRUE);
  clutter_actor_show (self->not_listed_button);
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->user_list));
}

/* Asking for a user name */

static void
show_realm_login_hint (ShellLoginDialog *self,
                       const char       *hint)
{
  GString *text;
  g_autofree char *message = NULL;

  if (!hint || !*hint)
    return;

  text = g_string_new (NULL);
  for (const char *p = hint; *p; p++)
    {
      if (*p != '%' || !p[1])
        {
          g_string_append_c (text, *p);
          continue;
        }
      p++;
      if (*p == 'U')
        g_string_append (text, "user");
      else if (*p == 'D')
        g_string_append (text, "DOMAIN");
    }

  /* Translators: this message is shown below the username entry field
   * to clue the user in on how to login to the local network realm */
  message = g_strdup_printf (_("(e.g., user or %s)"), text->str);
  g_string_free (text, TRUE);
  shell_auth_prompt_set_message (self->auth_prompt, message, SHELL_AUTH_MESSAGE_HINT);
}

static void
on_login_format_changed (ShellRealmManager *manager,
                         const char        *format,
                         ShellLoginDialog  *self)
{
  show_realm_login_hint (self, format);
}

static void
on_username_entered (ShellAuthPrompt  *prompt,
                     ShellLoginDialog *self)
{
  g_autofree char *answer = NULL;

  g_signal_handler_disconnect (prompt, self->next_signal_id);
  self->next_signal_id = 0;

  shell_auth_prompt_update_sensitivity (prompt, FALSE);
  answer = shell_auth_prompt_get_answer (prompt);
  g_set_object (&self->user, act_user_manager_get_user (self->user_manager, answer));
  update_sessions (self);
  shell_auth_prompt_clear (prompt, FALSE);
  shell_auth_prompt_begin (prompt, answer, NULL);
}

static void
ask_for_username_and_begin_verification (ShellLoginDialog *self)
{
  shell_auth_prompt_set_user (self->auth_prompt, NULL);
  shell_auth_prompt_update_entry (self->auth_prompt, FALSE);
  shell_auth_prompt_set_question (self->auth_prompt, _("Username"));

  show_realm_login_hint (self, shell_realm_manager_get_login_format (self->realm_manager));

  if (self->next_signal_id)
    g_signal_handler_disconnect (self->auth_prompt, self->next_signal_id);
  self->next_signal_id = g_signal_connect (self->auth_prompt, "next",
                                           G_CALLBACK (on_username_entered), self);

  shell_auth_menu_button_update_visibility (self->auth_menu_button, FALSE);
  show_prompt (self);
}

static void
hide_user_list_ask_for_username_and_begin_verification (ShellLoginDialog *self)
{
  hide_user_list (self);
  ask_for_username_and_begin_verification (self);
}

static void
hide_user_list_and_begin_verification (ShellLoginDialog *self)
{
  hide_user_list (self);
  shell_auth_prompt_set_user (self->auth_prompt, NULL);
  shell_auth_prompt_begin (self->auth_prompt, NULL, NULL);
}

/* Prompt and bottom buttons */

static void
show_prompt (ShellLoginDialog *self)
{
  ClutterActor *prompt = CLUTTER_ACTOR (self->auth_prompt);

  if (clutter_actor_is_visible (prompt))
    return;

  clutter_actor_set_opacity (prompt, 0);
  clutter_actor_show (prompt);
  shell_ease_opacity (prompt, 255, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  fade_in_banner_view (self);
}

static void
on_prompted (ShellAuthPrompt  *prompt,
             ShellLoginDialog *self)
{
  shell_auth_menu_button_update_visibility (self->auth_menu_button, TRUE);
  show_prompt (self);
}

static void
show_bottom_button_group (ShellLoginDialog *self)
{
  clutter_actor_set_reactive (self->bottom_button_group, TRUE);
  shell_ease_opacity (self->bottom_button_group, 255, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      NULL, NULL);
}

static void
hide_bottom_button_group (ShellLoginDialog *self)
{
  clutter_actor_set_reactive (self->bottom_button_group, FALSE);
  shell_ease_opacity (self->bottom_button_group, 0, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      NULL, NULL);
}

static void
on_verification_complete (ShellAuthPrompt  *prompt,
                          ShellLoginDialog *self)
{
  hide_bottom_button_group (self);
}

static void
on_loading (ShellAuthPrompt  *prompt,
            gboolean          loading,
            ShellLoginDialog *self)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->auth_menu_button), !loading);
}

/* Greeter */

static void on_session_opened (GdmGreeter *greeter, const char *service, const char *session_id,
                               ShellLoginDialog *self);
static void on_timed_login_requested (GdmGreeter *greeter, const char *user, int seconds,
                                      ShellLoginDialog *self);
static void ensure_greeter_proxy (ShellLoginDialog *self);

static void
on_greeter_connection_closed (GDBusConnection  *connection,
                              gboolean          vanished,
                              GError           *error,
                              ShellLoginDialog *self)
{
  g_signal_handlers_disconnect_by_data (connection, self);
  if (self->greeter)
    g_signal_handlers_disconnect_by_data (self->greeter, self);
  g_clear_object (&self->greeter);
  ensure_greeter_proxy (self);
}

static void
ensure_greeter_proxy (ShellLoginDialog *self)
{
  g_autoptr (GError) error = NULL;

  if (g_strcmp0 (g_getenv ("GDM_GREETER_TEST"), "1") == 0 || self->greeter)
    return;

  self->greeter = gdm_client_get_greeter_sync (self->client, NULL, &error);
  if (!self->greeter)
    {
      g_warning ("Login dialog: failed to get the greeter: %s", error->message);
      return;
    }

  g_signal_connect (g_dbus_proxy_get_connection (G_DBUS_PROXY (self->greeter)), "closed",
                    G_CALLBACK (on_greeter_connection_closed), self);
  g_signal_connect (self->greeter, "default-session-name-changed",
                    G_CALLBACK (on_default_session_changed), self);
  g_signal_connect (self->greeter, "session-opened", G_CALLBACK (on_session_opened), self);
  g_signal_connect (self->greeter, "timed-login-requested",
                    G_CALLBACK (on_timed_login_requested), self);
}

static void
on_reset (ShellAuthPrompt    *prompt,
          ShellAuthResetType  reset_type,
          ShellLoginDialog   *self)
{
  g_autoptr (ActUser) previous = g_steal_pointer (&self->user);

  ensure_greeter_proxy (self);
  show_bottom_button_group (self);

  if (self->next_signal_id)
    {
      g_signal_handler_disconnect (prompt, self->next_signal_id);
      self->next_signal_id = 0;
    }

  if (previous && reset_type == SHELL_AUTH_RESET_REUSE_USERNAME)
    {
      self->user = g_object_ref (previous);
      shell_auth_prompt_set_user (prompt, G_OBJECT (self->user));
      shell_auth_prompt_begin (prompt, act_user_get_user_name (previous), NULL);
    }
  else if (reset_type == SHELL_AUTH_RESET_PROVIDE_USERNAME)
    {
      if (self->disable_user_list != TRUE)
        show_user_list (self);
      else
        hide_user_list_ask_for_username_and_begin_verification (self);
    }
  else
    {
      hide_user_list_and_begin_verification (self);
    }
}

/* Fading the whole screen with the dialog */

/* The array holds a ref on each binding besides the one unbind drops */
static void
unbind_and_unref (gpointer binding)
{
  g_binding_unbind (binding);
  g_object_unref (binding);
}

static void
bind_opacity (ShellLoginDialog *self)
{
  ClutterActor *ui = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  ClutterActor *shield = shell_layout_manager_get_screen_shield_group (shell_layout_manager_get_default ());

  if (!self->opacity_bindings)
    self->opacity_bindings = g_ptr_array_new_with_free_func (unbind_and_unref);

  for (ClutterActor *c = clutter_actor_get_first_child (ui); c; c = clutter_actor_get_next_sibling (c))
    if (c != shield)
      g_ptr_array_add (self->opacity_bindings,
                       g_object_ref (g_object_bind_property (self, "opacity", c, "opacity", 0)));
}

static void
unbind_opacity (ShellLoginDialog *self)
{
  if (self->opacity_bindings)
    g_ptr_array_set_size (self->opacity_bindings, 0);
}

static void
on_activation_faded_in (ClutterActor *actor,
                        gboolean      finished,
                        gpointer      data)
{
  if (finished)
    unbind_opacity (SHELL_LOGIN_DIALOG (actor));
}

static void
login_screen_session_activated (ShellLoginDialog *self)
{
  ShellAuthPromptStatus status = shell_auth_prompt_get_verification_status (self->auth_prompt);

  if (clutter_actor_get_opacity (CLUTTER_ACTOR (self)) == 255 &&
      status == SHELL_AUTH_PROMPT_NOT_VERIFYING)
    return;

  if (status != SHELL_AUTH_PROMPT_NOT_VERIFYING)
    shell_auth_prompt_reset (self->auth_prompt, FALSE, FALSE);

  bind_opacity (self);
  shell_ease_opacity (CLUTTER_ACTOR (self), 255, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_activation_faded_in, NULL);
}

static void
on_greeter_session_properties (GDBusProxy       *proxy,
                               GVariant         *changed,
                               GStrv             invalidated,
                               ShellLoginDialog *self)
{
  g_autoptr (GVariant) active_changed = g_variant_lookup_value (changed, "Active", NULL);

  if (active_changed && shell_util_dbus_proxy_get_boolean (proxy, "Active"))
    login_screen_session_activated (self);
}

static void
on_greeter_session (GObject      *source,
                    GAsyncResult *res,
                    gpointer      data)
{
  GDBusProxy *proxy = shell_login_manager_get_current_session_proxy_finish (SHELL_LOGIN_MANAGER (source),
                                                                          res, NULL);
  ShellLoginDialog *self;

  if (!proxy)
    return;

  self = data;
  if (g_cancellable_is_cancelled (self->cancellable))
    {
      g_object_unref (proxy);
      return;
    }

  self->greeter_session = proxy;
  g_signal_connect (proxy, "g-properties-changed", G_CALLBACK (on_greeter_session_properties), self);
}

/* Starting the session */

static void
on_session_start_faded (ClutterActor *actor,
                        gboolean      finished,
                        gpointer      data)
{
  ShellLoginDialog *self = SHELL_LOGIN_DIALOG (actor);
  g_autofree char *service = data;

  if (!finished)   /* GNOME's onComplete: only a finished fade */
    return;

  if (self->greeter)
    gdm_greeter_call_start_session_when_ready (self->greeter, service, TRUE, NULL,
                                               on_greeter_call_done, (gpointer) "start-session");
  unbind_opacity (self);
}

static void
start_session (ShellLoginDialog *self,
               const char       *service)
{
  bind_opacity (self);
  shell_ease_opacity (CLUTTER_ACTOR (self), 0, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_session_start_faded, g_strdup (service));
}

typedef struct
{
  ShellLoginDialog *self;
  char *service;
} StartData;

static void
start_data_free (StartData *data)
{
  g_object_unref (data->self);
  g_free (data->service);
  g_free (data);
}

static void
start_session_when_done (gpointer user_data)
{
  StartData *data = user_data;

  start_session (data->self, data->service);
  start_data_free (data);
}

static void
finish_and_start_session (ShellLoginDialog *self,
                          const char       *service)
{
  StartData *data = g_new0 (StartData, 1);

  data->self = g_object_ref (self);
  data->service = g_strdup (service);
  shell_auth_prompt_finish (self->auth_prompt, start_session_when_done, data);
}

/* Another session for the same user */

typedef struct
{
  ShellLoginDialog *self;
  ShellConflictingSessionDialog *dialog;
  GDBusProxy *session;
  char *service;
  char *session_id;
  guint timeout_id;
} ConflictData;

static void
conflict_data_free (ConflictData *data)
{
  g_clear_handle_id (&data->timeout_id, g_source_remove);
  g_signal_handlers_disconnect_by_data (shell_login_manager_get_default (), data);
  g_object_unref (data->self);
  g_object_unref (data->session);
  g_free (data->service);
  g_free (data->session_id);
  g_free (data);
}

static void
on_conflict_notification_destroy (ShellNotification *notification,
                                  int                reason,
                                  ShellLoginDialog  *self)
{
  self->conflicting_session_notification = NULL;
}

static void
notify_conflict_dialog_closed (ShellLoginDialog *self)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  ShellNotification *notification = shell_notification_new (source);

  shell_notification_set_title (notification, _("Login Attempt Timed Out"));
  shell_notification_set_body (notification, _("Login took too long, please try again"));
  shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_CRITICAL);
  shell_notification_set_is_transient (notification, TRUE);
  g_signal_connect (notification, "destroy", G_CALLBACK (on_conflict_notification_destroy), self);
  self->conflicting_session_notification = notification;

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);   /* the source holds it until it's destroyed */
}

static void
on_conflict_timeout (gpointer user_data)
{
  ConflictData *data = user_data;

  /* close() can free @data at once (no fade with animations off) */
  g_autoptr (ShellLoginDialog) self = g_object_ref (data->self);

  data->timeout_id = 0;
  notify_conflict_dialog_closed (self);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (data->dialog));
  shell_auth_prompt_reset (self->auth_prompt, FALSE, FALSE);
}

static void
on_conflict_session_removed (ShellLoginManager *manager,
                             const char        *session_id,
                             ConflictData      *data)
{
  g_autoptr (ShellLoginDialog) self = NULL;
  g_autofree char *service = NULL;

  if (g_strcmp0 (session_id, data->session_id) != 0)
    return;

  /* close() can free @data at once (no fade with animations off) */
  self = g_object_ref (data->self);
  service = g_strdup (data->service);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (data->dialog));
  finish_and_start_session (self, service);
}

static void
on_conflict_cancel (ShellConflictingSessionDialog *dialog,
                    ConflictData                  *data)
{
  /* close() can free @data at once (no fade with animations off) */
  g_autoptr (ShellLoginDialog) self = g_object_ref (data->self);

  shell_modal_dialog_close (SHELL_MODAL_DIALOG (dialog));
  shell_auth_prompt_reset (self->auth_prompt, FALSE, FALSE);
}

static void
on_conflict_force_stop (ShellConflictingSessionDialog *dialog,
                        ConflictData                  *data)
{
  if (data->self->greeter)
    gdm_greeter_call_stop_conflicting_session (data->self->greeter, NULL, on_greeter_call_done,
                                               (gpointer) "stop-conflicting");
}

static void
on_conflict_closed (ShellConflictingSessionDialog *dialog,
                    ConflictData                  *data)
{
  g_signal_handlers_disconnect_by_data (dialog, data);
  conflict_data_free (data);
}

static void
show_conflicting_session_dialog (ShellLoginDialog *self,
                                 const char       *service,
                                 GDBusProxy       *session)
{
  ConflictData *data = g_new0 (ConflictData, 1);
  g_autoptr (GVariant) id = g_dbus_proxy_get_cached_property (session, "Id");

  data->self = g_object_ref (self);
  data->session = g_object_ref (session);
  data->service = g_strdup (service);
  data->session_id = id ? g_variant_dup_string (id, NULL) : NULL;
  data->dialog = shell_conflicting_session_dialog_new (session, self->greeter_session);

  data->timeout_id = g_timeout_add_seconds_once (CONFLICTING_SESSION_DIALOG_TIMEOUT,
                                                 on_conflict_timeout, data);
  g_source_set_name_by_id (data->timeout_id, "[nitronic-shell] login session conflict timeout");
  g_signal_connect (shell_login_manager_get_default (), "session-removed",
                    G_CALLBACK (on_conflict_session_removed), data);
  g_signal_connect (data->dialog, "cancel", G_CALLBACK (on_conflict_cancel), data);
  g_signal_connect (data->dialog, "force-stop", G_CALLBACK (on_conflict_force_stop), data);
  g_signal_connect (data->dialog, "closed", G_CALLBACK (on_conflict_closed), data);

  shell_modal_dialog_open (SHELL_MODAL_DIALOG (data->dialog));
}

typedef struct
{
  ShellLoginDialog *self;
  char *service;
  char *session_id;
  GVariant *sessions;
  char *owner;
  gsize index;
} FindData;

static void
find_data_free (FindData *data)
{
  g_object_unref (data->self);
  g_free (data->service);
  g_free (data->session_id);
  g_clear_pointer (&data->sessions, g_variant_unref);
  g_free (data->owner);
  g_free (data);
}

static void find_next_session (FindData *data);

static gboolean
session_prop_is (GDBusProxy  *session,
                 const char  *name,
                 const char  *a,
                 const char  *b)
{
  g_autofree char *value = shell_util_dbus_proxy_dup_string (session, name);

  return g_strcmp0 (value, a) == 0 || g_strcmp0 (value, b) == 0;
}

static void
on_candidate_session (GObject      *source,
                      GAsyncResult *res,
                      gpointer      user_data)
{
  FindData *data = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusProxy) session =
    shell_login_manager_get_session_proxy_finish (SHELL_LOGIN_MANAGER (source), res, &error);

  if (session &&
      session_prop_is (session, "Type", "wayland", "x11") &&
      session_prop_is (session, "State", "active", "online"))
    {
      show_conflicting_session_dialog (data->self, data->service, session);
      find_data_free (data);
      return;
    }

  data->index++;
  find_next_session (data);
}

static void
find_next_session (FindData *data)
{
  gsize n = g_variant_n_children (data->sessions);

  for (; data->index < n; data->index++)
    {
      const char *id, *user, *path;

      g_variant_get_child (data->sessions, data->index, "(&su&s&s&o)", &id, NULL, &user, NULL, &path);
      if (g_str_equal (id, data->session_id) || g_strcmp0 (user, data->owner) != 0)
        continue;

      shell_login_manager_get_session_proxy (shell_login_manager_get_default (), path, NULL,
                                             on_candidate_session, data);
      return;
    }

  /* No conflict */
  finish_and_start_session (data->self, data->service);
  find_data_free (data);
}

static void
on_sessions_listed (GObject      *source,
                    GAsyncResult *res,
                    gpointer      user_data)
{
  FindData *data = user_data;
  gsize n;

  data->sessions = shell_login_manager_list_sessions_finish (SHELL_LOGIN_MANAGER (source), res, NULL);
  n = data->sessions ? g_variant_n_children (data->sessions) : 0;

  for (gsize i = 0; i < n; i++)
    {
      const char *id, *user;

      g_variant_get_child (data->sessions, i, "(&su&s&s&o)", &id, NULL, &user, NULL, NULL);
      if (g_str_equal (id, data->session_id))
        {
          data->owner = g_strdup (user);
          break;
        }
    }

  if (!data->owner)
    {
      g_warning ("Login dialog: failed to start session '%s': it is not listed", data->session_id);
      shell_auth_prompt_reset (data->self->auth_prompt, FALSE, FALSE);
      find_data_free (data);
      return;
    }

  find_next_session (data);
}

static void
on_session_opened (GdmGreeter       *greeter,
                   const char       *service,
                   const char       *session_id,
                   ShellLoginDialog *self)
{
  FindData *data;

  if (!session_id || !*session_id)
    {
      finish_and_start_session (self, service);
      return;
    }

  data = g_new0 (FindData, 1);
  data->self = g_object_ref (self);
  data->service = g_strdup (service);
  data->session_id = g_strdup (session_id);
  shell_login_manager_list_sessions (shell_login_manager_get_default (), NULL,
                                     on_sessions_listed, data);
}

/* Timed login */

static void
on_item_for_user_added (ShellUserList     *list,
                        ShellUserListItem *item,
                        ShellHold         *hold)
{
  const char *name = g_object_get_data (G_OBJECT (hold), "shell-user-name");

  if (user_list_get_item (list, name))
    shell_hold_release (hold);
}

static void
on_wait_released (ShellHold     *hold,
                  ShellUserList *list)
{
  g_signal_handlers_disconnect_by_func (list, on_item_for_user_added, hold);
}

static ShellHold *
wait_for_item_for_user (ShellLoginDialog *self,
                        const char       *user_name)
{
  ShellHold *hold;

  if (user_list_get_item (self->user_list, user_name))
    return NULL;

  hold = shell_hold_new ();
  g_object_set_data_full (G_OBJECT (hold), "shell-user-name", g_strdup (user_name), g_free);
  g_signal_connect_object (self->user_list, "item-added", G_CALLBACK (on_item_for_user_added),
                           hold, 0);
  g_signal_connect_object (hold, "release", G_CALLBACK (on_wait_released), self->user_list, 0);
  return hold;
}

static gboolean
on_idle_threshold (gpointer user_data)
{
  ShellHold *hold = user_data;
  ShellLoginDialog *self = g_object_get_data (G_OBJECT (hold), "shell-dialog");

  self->timed_login_idle_timeout_id = 0;
  g_clear_object (&self->timed_login_idle_hold);
  shell_hold_release (hold);
  return G_SOURCE_REMOVE;
}

/* Stops the idle wait. Its hold is released, not dropped: the batch waiting
 * on it (already cancelled) then lets go of the hold and of itself. */
static void
stop_timed_login_idle (ShellLoginDialog *self)
{
  g_autoptr (ShellHold) hold = g_steal_pointer (&self->timed_login_idle_hold);

  g_clear_handle_id (&self->timed_login_idle_timeout_id, g_source_remove);
  if (hold && shell_hold_is_acquired (hold))
    shell_hold_release (hold);
}

static ShellHold *
block_timed_login_until_idle (ShellLoginDialog *self)
{
  ShellHold *hold = shell_hold_new ();

  g_object_set_data (G_OBJECT (hold), "shell-dialog", self);
  stop_timed_login_idle (self);
  self->timed_login_idle_hold = g_object_ref (hold);
  self->timed_login_idle_timeout_id =
    g_timeout_add_seconds_full (G_PRIORITY_DEFAULT, TIMED_LOGIN_IDLE_THRESHOLD,
                                on_idle_threshold,
                                g_object_ref (hold), g_object_unref);
  g_source_set_name_by_id (self->timed_login_idle_timeout_id, "[nitronic-shell] timed login idle");
  return hold;
}

static ShellHold *
timed_task_wait_for_item (gpointer data)
{
  ShellLoginDialog *self = data;

  if (self->disable_user_list == TRUE)
    return NULL;

  g_clear_object (&self->timed_login_user_list_hold);
  self->timed_login_user_list_hold = wait_for_item_for_user (self, self->timed_login_user);
  return self->timed_login_user_list_hold ? g_object_ref (self->timed_login_user_list_hold) : NULL;
}

static ShellHold *
timed_task_pick_item (gpointer data)
{
  ShellLoginDialog *self = data;

  g_clear_object (&self->timed_login_user_list_hold);

  if (self->disable_user_list == TRUE)
    {
      g_set_weak_pointer (&self->timed_login_item, CLUTTER_ACTOR (self->auth_prompt));
      shell_auth_prompt_hide_timed_login_indicator (self->auth_prompt);
    }
  else
    {
      /* Weak: the user can be removed during the idle wait */
      g_set_weak_pointer (&self->timed_login_item,
                          CLUTTER_ACTOR (user_list_get_item (self->user_list, self->timed_login_user)));
      if (self->timed_login_item)
        user_list_item_hide_timed_login_indicator (SHELL_USER_LIST_ITEM (self->timed_login_item));
    }
  return NULL;
}

static ShellHold *
timed_task_jump (gpointer data)
{
  ShellLoginDialog *self = data;
  gboolean loaded;

  if (self->disable_user_list == TRUE || !self->timed_login_item)
    return NULL;

  /* Just starting out: start on the right item */
  g_object_get (self->user_manager, "is-loaded", &loaded, NULL);
  if (!loaded)
    user_list_jump_to_item (self->user_list, self->timed_login_item);
  return NULL;
}

static ShellHold *
timed_task_wait_idle (gpointer data)
{
  ShellLoginDialog *self = data;

  /* Hold the countdown until a few seconds after the user stops
   * interacting, unless the delay is very short */
  if (self->timed_login_delay > TIMED_LOGIN_IDLE_THRESHOLD)
    {
      self->timed_login_animation_time = self->timed_login_delay - TIMED_LOGIN_IDLE_THRESHOLD;
      return block_timed_login_until_idle (self);
    }

  self->timed_login_animation_time = self->timed_login_delay;
  return NULL;
}

static ShellHold *
timed_task_focus_item (gpointer data)
{
  ShellLoginDialog *self = data;

  if (self->disable_user_list == TRUE || !self->timed_login_item)
    return NULL;

  /* After the idle wait, make sure the indicator shows */
  if (self->timed_login_delay > TIMED_LOGIN_IDLE_THRESHOLD &&
      clutter_actor_is_visible (CLUTTER_ACTOR (self->auth_prompt)))
    shell_auth_prompt_cancel (self->auth_prompt);

  if (self->timed_login_delay > TIMED_LOGIN_IDLE_THRESHOLD || self->timed_login_first_run)
    {
      user_list_scroll_to_item (self->user_list, self->timed_login_item);
      clutter_actor_grab_key_focus (self->timed_login_item);
    }
  return NULL;
}

static ShellHold *
timed_task_countdown (gpointer data)
{
  ShellLoginDialog *self = data;

  if (!self->timed_login_item)
    return NULL;
  /* Kept so an interrupted run can release it: hiding the indicator removes
   * the tick that would, and the cancelled batch would wait on it forever */
  g_clear_object (&self->timed_login_countdown_hold);
  if (SHELL_IS_AUTH_PROMPT (self->timed_login_item))
    self->timed_login_countdown_hold =
      shell_auth_prompt_show_timed_login_indicator (self->auth_prompt,
                                                    self->timed_login_animation_time);
  else
    self->timed_login_countdown_hold =
      user_list_item_show_timed_login_indicator (SHELL_USER_LIST_ITEM (self->timed_login_item),
                                                 self->timed_login_animation_time);
  return self->timed_login_countdown_hold ? g_object_ref (self->timed_login_countdown_hold) : NULL;
}

static ShellHold *
timed_task_login (gpointer data)
{
  ShellLoginDialog *self = data;

  g_clear_pointer (&self->timed_login_batch, shell_batch_unref);
  if (self->greeter)
    gdm_greeter_call_begin_auto_login (self->greeter, self->timed_login_user, NULL,
                                       on_greeter_call_done, (gpointer) "auto-login");
  return NULL;
}

static void
start_timed_login (ShellLoginDialog *self)
{
  static const ShellBatchTask tasks[] = {
    timed_task_wait_for_item,
    timed_task_pick_item,
    timed_task_jump,
    timed_task_wait_idle,
    timed_task_focus_item,
    timed_task_countdown,
    timed_task_login,
  };
  g_autoptr (ShellBatch) batch = NULL;

  self->timed_login_first_run = TRUE;

  /* Drop the old run */
  if (self->timed_login_batch)
    {
      shell_batch_cancel (self->timed_login_batch);
      g_clear_pointer (&self->timed_login_batch, shell_batch_unref);
      self->timed_login_first_run = FALSE;
    }

  /* Released, not dropped, as the idle hold below: the cancelled batch
   * waiting on it then lets go of it and of itself */
  {
    g_autoptr (ShellHold) countdown = g_steal_pointer (&self->timed_login_countdown_hold);

    if (countdown && shell_hold_is_acquired (countdown))
      shell_hold_release (countdown);
  }

  stop_timed_login_idle (self);

  g_clear_weak_pointer (&self->timed_login_item);
  batch = shell_batch_new_consecutive (self, tasks, G_N_ELEMENTS (tasks));
  self->timed_login_batch = shell_batch_ref (batch);
  shell_batch_run (batch);
}

static gboolean
on_timed_login_click (ClutterGesture   *gesture,
                      ShellLoginDialog *self)
{
  start_timed_login (self);
  return FALSE;
}

static gboolean
on_timed_login_key (ClutterKeyController *controller,
                    ShellLoginDialog     *self)
{
  start_timed_login (self);
  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_timed_login_requested (GdmGreeter       *greeter,
                          const char       *user,
                          int               seconds,
                          ShellLoginDialog *self)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterAction *click, *keys;

  if (self->timed_login_batch)
    return;

  g_free (self->timed_login_user);
  self->timed_login_user = g_strdup (user);
  self->timed_login_delay = seconds;
  start_timed_login (self);

  if (self->timed_login_watching)
    return;
  self->timed_login_watching = TRUE;

  /* Restart the countdown on any interaction */
  click = g_object_new (CLUTTER_TYPE_CLICK_GESTURE, "recognize-on-press", TRUE, NULL);
  g_signal_connect_object (click, "may-recognize", G_CALLBACK (on_timed_login_click), self, 0);
  clutter_actor_add_action_full (stage, "timed-login-click-capture",
                                 CLUTTER_PHASE_CAPTURE, click);

  keys = clutter_key_controller_new (NULL);
  g_signal_connect_object (keys, "key-press", G_CALLBACK (on_timed_login_key), self, 0);
  clutter_actor_add_action_full (stage, "timed-login-key-capture",
                                 CLUTTER_PHASE_CAPTURE, keys);
}

/* Activation */

static ShellHold *
fade_out_user_selection (gpointer data)
{
  ShellLoginDialog *self = data;

  return clone_and_fade_out_actor (self->user_selection_box);
}

static ShellHold *
begin_verification_for_item (gpointer data)
{
  ShellLoginDialog *self = data;
  ShellHold *hold = shell_hold_new ();

  shell_auth_prompt_set_user (self->auth_prompt, G_OBJECT (self->user));
  shell_auth_prompt_begin (self->auth_prompt, act_user_get_user_name (self->user), hold);
  return hold;
}

static void
on_user_list_activate (ShellUserList     *list,
                       ShellUserListItem *item,
                       ShellLoginDialog  *self)
{
  static const ShellBatchTask tasks[] = { fade_out_user_selection, begin_verification_for_item };
  g_autoptr (ShellBatch) batch = NULL;

  g_set_object (&self->user, item->user);
  update_sessions (self);
  update_cancel_button (self);

  if (self->conflicting_session_notification)
    shell_notification_destroy (self->conflicting_session_notification,
                                SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);

  batch = shell_batch_new_concurrent (self, tasks, G_N_ELEMENTS (tasks));
  shell_batch_run (batch);
}

static void
on_not_listed_clicked (StButton         *button,
                       int               mouse_button,
                       ShellLoginDialog *self)
{
  hide_user_list_ask_for_username_and_begin_verification (self);
}

static void
on_startup_complete (ShellLoginDialog *self)
{
  update_disable_user_list (self);
}

/* Lifetime */

static void
shell_login_dialog_dispose (GObject *object)
{
  ShellLoginDialog *self = SHELL_LOGIN_DIALOG (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_weak_pointer (&self->timed_login_item);
  g_clear_handle_id (&self->logo_scale_update_id, clutter_threads_remove_repaint_func);

  if (self->settings)
    g_signal_handlers_disconnect_by_data (self->settings, self);
  g_clear_object (&self->settings);
  if (self->texture_cache)
    g_signal_handlers_disconnect_by_func (self->texture_cache, on_texture_file_changed, self);
  self->texture_cache = NULL;
  if (self->user_manager)
    g_signal_handlers_disconnect_by_data (self->user_manager, self);
  g_clear_object (&self->user_manager);
  g_signal_handlers_disconnect_by_func (shell_layout_manager_get_default (), on_startup_complete, self);

  if (self->greeter)
    {
      g_signal_handlers_disconnect_by_data (g_dbus_proxy_get_connection (G_DBUS_PROXY (self->greeter)), self);
      g_signal_handlers_disconnect_by_data (self->greeter, self);
    }
  g_clear_object (&self->greeter);
  if (self->greeter_session)
    g_signal_handlers_disconnect_by_data (self->greeter_session, self);
  g_clear_object (&self->greeter_session);

  if (self->realm_manager)
    {
      g_signal_handlers_disconnect_by_data (self->realm_manager, self);
      shell_realm_manager_release (self->realm_manager);
    }
  g_clear_object (&self->realm_manager);

  if (self->banner_message_monitor)
    g_signal_handlers_disconnect_by_data (self->banner_message_monitor, self);
  g_clear_object (&self->banner_message_monitor);
  g_clear_object (&self->banner_message_file);
  g_clear_object (&self->logo_file);

  if (self->timed_login_batch)
    shell_batch_cancel (self->timed_login_batch);
  g_clear_pointer (&self->timed_login_batch, shell_batch_unref);
  g_clear_object (&self->timed_login_user_list_hold);
  stop_timed_login_idle (self);
  if (self->timed_login_countdown_hold && shell_hold_is_acquired (self->timed_login_countdown_hold))
    shell_hold_release (self->timed_login_countdown_hold);
  g_clear_object (&self->timed_login_countdown_hold);
  g_clear_pointer (&self->opacity_bindings, g_ptr_array_unref);
  g_clear_pointer (&self->selected_auth_mechanism, json_object_unref);
  g_clear_object (&self->user);
  g_clear_object (&self->client);

  G_OBJECT_CLASS (shell_login_dialog_parent_class)->dispose (object);
}

static void
shell_login_dialog_finalize (GObject *object)
{
  g_free (SHELL_LOGIN_DIALOG (object)->timed_login_user);
  G_OBJECT_CLASS (shell_login_dialog_parent_class)->finalize (object);
}

static void
shell_login_dialog_class_init (ShellLoginDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_login_dialog_dispose;
  G_OBJECT_CLASS (klass)->finalize = shell_login_dialog_finalize;
  CLUTTER_ACTOR_CLASS (klass)->allocate = shell_login_dialog_allocate;

  signals[FAILED] = g_signal_new ("failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[WAKE_UP_SCREEN] = g_signal_new ("wake-up-screen", G_TYPE_FROM_CLASS (klass),
                                          G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_login_dialog_init (ShellLoginDialog *self)
{
  self->disable_user_list = -1;
  self->cancellable = g_cancellable_new ();
}

static void
create_auth_menu_button (ShellLoginDialog *self)
{
  const char *order[] = { PRIMARY_LOGIN_METHOD_SECTION_NAME, SESSION_TYPE_SECTION_NAME, NULL };

  self->auth_menu_button = shell_auth_menu_button_new (order, TRUE);
  g_object_set (self->auth_menu_button, "accessible-name", _("Login Options"), NULL);
  g_signal_connect (self->auth_menu_button, "active-item-changed",
                    G_CALLBACK (on_active_item_changed), self);
  clutter_actor_add_child (self->bottom_button_group, CLUTTER_ACTOR (self->auth_menu_button));
}

/**
 * shell_login_dialog_new:
 * @parent: the actor to add the dialog to
 *
 * Returns: (transfer none): the login screen
 */
ShellLoginDialog *
shell_login_dialog_new (ClutterActor *parent)
{
  ShellLoginDialog *self = g_object_new (SHELL_TYPE_LOGIN_DIALOG, "style-class", "login-dialog",
                                         "visible", FALSE, "reactive", TRUE,
                                         "accessible-role", ATK_ROLE_WINDOW, NULL);
  const char *extensions[] = {
    gdm_user_verifier_choice_list_interface_info ()->name,
    gdm_user_verifier_custom_json_interface_info ()->name,
    NULL,
  };
  ClutterActor *not_listed_label, *banner_box;

  clutter_actor_add_constraint (CLUTTER_ACTOR (self), g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT, "primary", TRUE, NULL));
  clutter_actor_add_child (parent, CLUTTER_ACTOR (self));

  self->user_manager = g_object_ref (act_user_manager_get_default ());
  self->client = gdm_client_new ();
  gdm_client_set_enabled_extensions (self->client, extensions);

  self->settings = g_settings_new (SHELL_LOGIN_SCREEN_SCHEMA);
  g_signal_connect_swapped (self->settings, "changed::" BANNER_MESSAGE_KEY,
                            G_CALLBACK (update_banner), self);
  g_signal_connect_swapped (self->settings, "changed::" BANNER_MESSAGE_TEXT_KEY,
                            G_CALLBACK (update_banner), self);
  g_signal_connect_swapped (self->settings, "changed::" BANNER_MESSAGE_SOURCE_KEY,
                            G_CALLBACK (on_banner_source_changed), self);
  g_signal_connect_swapped (self->settings, "changed::" BANNER_MESSAGE_PATH_KEY,
                            G_CALLBACK (on_banner_source_changed), self);
  g_signal_connect_swapped (self->settings, "changed::" DISABLE_USER_LIST_KEY,
                            G_CALLBACK (update_disable_user_list), self);
  g_signal_connect_swapped (self->settings, "changed::" LOGO_KEY, G_CALLBACK (update_logo), self);

  self->texture_cache = st_texture_cache_get_default ();
  g_signal_connect (self->texture_cache, "texture-file-changed",
                    G_CALLBACK (on_texture_file_changed), self);

  self->user_selection_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                           "style-class", "login-dialog-user-selection-box",
                                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                           "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                           "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                           "visible", FALSE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->user_selection_box);

  self->user_list = user_list_new ();
  clutter_actor_add_child (self->user_selection_box, CLUTTER_ACTOR (self->user_list));

  self->auth_prompt = shell_auth_prompt_new (self->client, SHELL_AUTH_PROMPT_UNLOCK_OR_LOG_IN);
  g_signal_connect (self->auth_prompt, "prompted", G_CALLBACK (on_prompted), self);
  g_signal_connect (self->auth_prompt, "reset", G_CALLBACK (on_reset), self);
  g_signal_connect (self->auth_prompt, "verification-complete",
                    G_CALLBACK (on_verification_complete), self);
  g_signal_connect (self->auth_prompt, "loading", G_CALLBACK (on_loading), self);
  g_signal_connect (self->auth_prompt, "mechanisms-changed", G_CALLBACK (on_mechanisms_changed), self);
  g_signal_connect_swapped (self->auth_prompt, "notify::verification-status",
                            G_CALLBACK (update_cancel_button), self);
  clutter_actor_hide (CLUTTER_ACTOR (self->auth_prompt));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->auth_prompt));

  /* translators: this message is shown below the user list on the
   * login screen. It can be activated to reveal an entry for
   * manually entering the username. */
  not_listed_label = g_object_new (ST_TYPE_LABEL, "text", _("Not listed?"),
                                   "style-class", "login-dialog-not-listed-label", NULL);
  self->not_listed_button = g_object_new (ST_TYPE_BUTTON,
                                          "style-class", "login-dialog-not-listed-button",
                                          "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                          "can-focus", TRUE, "child", not_listed_label,
                                          "reactive", TRUE,
                                          "x-align", CLUTTER_ACTOR_ALIGN_START,
                                          "label-actor", not_listed_label,
                                          "visible", FALSE, NULL);
  g_signal_connect (self->not_listed_button, "clicked", G_CALLBACK (on_not_listed_clicked), self);
  clutter_actor_add_child (self->user_selection_box, self->not_listed_button);

  banner_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  self->banner_view = g_object_new (ST_TYPE_SCROLL_VIEW, "style-class", "login-dialog-banner-view",
                                    "opacity", 0, "child", banner_box, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->banner_view);

  self->banner_label = g_object_new (ST_TYPE_LABEL, "style-class", "login-dialog-banner",
                                     "text", "", NULL);
  clutter_text_set_line_wrap (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self->banner_label))), TRUE);
  clutter_text_set_ellipsize (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self->banner_label))),
                              PANGO_ELLIPSIZE_NONE);
  clutter_actor_add_child (banner_box, self->banner_label);

  update_banner_message_file (self);
  update_banner (self);

  self->bottom_button_group = g_object_new (ST_TYPE_BOX_LAYOUT,
                                            "style-class", "login-dialog-bottom-button-group", NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->bottom_button_group);

  create_auth_menu_button (self);

  self->a11y_menu_button = a11y_menu_button_new ();
  clutter_actor_add_child (self->bottom_button_group, self->a11y_menu_button);

  self->logo_bin = g_object_new (ST_TYPE_WIDGET, "style-class", "login-dialog-logo-bin",
                                 "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "y-align", CLUTTER_ACTOR_ALIGN_END, NULL);
  g_signal_connect_swapped (self->logo_bin, "resource-scale-changed",
                            G_CALLBACK (on_logo_scale_changed), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->logo_bin);
  update_logo (self);

  g_signal_connect (self->user_list, "activate", G_CALLBACK (on_user_list_activate), self);

  self->realm_manager = shell_realm_manager_new ();
  g_signal_connect (self->realm_manager, "login-format-changed",
                    G_CALLBACK (on_login_format_changed), self);

  shell_login_manager_get_current_session_proxy (shell_login_manager_get_default (),
                                                 self->cancellable, on_greeter_session, self);

  /* With the user list enabled it takes key focus; wait for the screen
   * shield, so it doesn't take the focus away later */
  g_signal_connect_swapped (shell_layout_manager_get_default (), "startup-complete",
                            G_CALLBACK (on_startup_complete), self);

  return self;
}

void
shell_login_dialog_activate (ShellLoginDialog *self)
{
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->user_list));
  clutter_actor_show (CLUTTER_ACTOR (self));
}

gboolean
shell_login_dialog_open (ShellLoginDialog *self)
{
  shell_ctrl_alt_tab_manager_add_group (shell_ctrl_alt_tab_manager_get_default (),
                                        CLUTTER_ACTOR (self), _("Login Window"),
                                        "dialog-password-symbolic",
                                        SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE);
  shell_login_dialog_activate (self);

  clutter_actor_set_opacity (CLUTTER_ACTOR (self), 0);

  self->grab = shell_global_push_modal (shell_global_get (),
                                        CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())),
                                        SHELL_ACTION_MODE_LOGIN_SCREEN);

  shell_ease_opacity (CLUTTER_ACTOR (self), 255, 1000, CLUTTER_EASE_IN_QUAD, NULL, NULL);
  return TRUE;
}

void
shell_login_dialog_cancel (ShellLoginDialog *self)
{
  shell_auth_prompt_cancel (self->auth_prompt);
}

void
shell_login_dialog_finish (ShellLoginDialog    *self,
                           ShellLockDialogDone  done,
                           gpointer             user_data)
{
  shell_auth_prompt_finish (self->auth_prompt, done, user_data);
}
