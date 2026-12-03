/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The context menu of text entries: Copy, Paste, and Show/Hide Text for
 * password entries. Opens on a secondary click or the menu key.
 * Replaces js/ui/shellEntry.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>

#include "shell-entry-menu.h"
#include "shell-global.h"
#include "shell-layout-manager.h"

#define SHELL_TYPE_ENTRY_MENU (shell_entry_menu_get_type ())
G_DECLARE_FINAL_TYPE (ShellEntryMenu, shell_entry_menu, SHELL, ENTRY_MENU, ShellPopupMenu)

struct _ShellEntryMenu
{
  ShellPopupMenu parent_instance;

  StEntry *entry;   /* weak */
  /* weak: the clipboard reply can land after the menu was destroyed */
  ShellPopupMenuItem *copy_item;
  ShellPopupMenuItem *paste_item;
  ShellPopupMenuItem *password_item;
};

G_DEFINE_FINAL_TYPE (ShellEntryMenu, shell_entry_menu, SHELL_TYPE_POPUP_MENU)

static GQuark menu_quark;
static GQuark manager_quark;

static void
on_paste_text (StClipboard *clipboard,
               const char  *text,
               gpointer     user_data)
{
  g_autoptr (ShellEntryMenu) self = user_data;

  if (!self->entry || !self->paste_item)
    return;

  shell_popup_base_menu_item_set_sensitive (SHELL_POPUP_BASE_MENU_ITEM (self->paste_item),
                                            text && *text);
}

static void
update_items (ShellEntryMenu *self)
{
  ClutterText *text = (st_entry_get_clutter_text (self->entry));
  g_autofree char *selection = clutter_text_get_selection (text);

  st_clipboard_get_text (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD,
                         on_paste_text, g_object_ref (self));

  shell_popup_base_menu_item_set_sensitive (SHELL_POPUP_BASE_MENU_ITEM (self->copy_item),
                                            !clutter_text_get_password_char (text) &&
                                            selection && *selection);

  if (self->password_item)
    {
      gboolean visible = st_password_entry_get_password_visible (ST_PASSWORD_ENTRY (self->entry));

      st_label_set_text (shell_popup_menu_item_get_label (self->password_item),
                         visible ? _("Hide Text") : _("Show Text"));
    }
}

static gboolean
shell_entry_menu_open (ShellPopupMenuBase  *base,
                       ShellPopupAnimation  animation)
{
  ShellEntryMenu *self = SHELL_ENTRY_MENU (base);
  ClutterActor *actor;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_entry_menu_parent_class)->open (base, animation))
    return FALSE;

  if (!self->entry)
    return TRUE;

  update_items (self);
  st_widget_add_style_pseudo_class (ST_WIDGET (self->entry), "focus");

  actor = shell_popup_menu_base_get_actor (base);
  if (!st_widget_navigate_focus (ST_WIDGET (actor), NULL, ST_DIR_TAB_FORWARD, FALSE))
    clutter_actor_grab_key_focus (actor);

  return TRUE;
}

static void
on_copy (ClutterEvent *event,
         gpointer      user_data)
{
  ShellEntryMenu *self = user_data;
  g_autofree char *selection = NULL;

  if (!self->entry)
    return;

  selection = clutter_text_get_selection ((st_entry_get_clutter_text (self->entry)));
  st_clipboard_set_text (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD, selection);
}

static void
on_paste_ready (StClipboard *clipboard,
                const char  *text,
                gpointer     user_data)
{
  g_autoptr (ShellEntryMenu) self = user_data;
  ClutterText *clutter_text;

  if (!text || !self->entry)
    return;

  clutter_text = (st_entry_get_clutter_text (self->entry));
  clutter_text_delete_selection (clutter_text);
  clutter_text_insert_text (clutter_text, text, clutter_text_get_cursor_position (clutter_text));
}

static void
on_paste (ClutterEvent *event,
          gpointer      user_data)
{
  st_clipboard_get_text (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD,
                         on_paste_ready, g_object_ref (user_data));
}

static void
on_toggle_password (ClutterEvent *event,
                    gpointer      user_data)
{
  ShellEntryMenu *self = user_data;
  StPasswordEntry *entry;

  if (!self->entry)
    return;

  entry = ST_PASSWORD_ENTRY (self->entry);
  st_password_entry_set_password_visible (entry, !st_password_entry_get_password_visible (entry));
}

static void
shell_entry_menu_dispose (GObject *object)
{
  ShellEntryMenu *self = SHELL_ENTRY_MENU (object);

  g_clear_weak_pointer (&self->entry);
  g_clear_weak_pointer (&self->copy_item);
  g_clear_weak_pointer (&self->paste_item);
  g_clear_weak_pointer (&self->password_item);

  G_OBJECT_CLASS (shell_entry_menu_parent_class)->dispose (object);
}

static void
shell_entry_menu_class_init (ShellEntryMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->dispose = shell_entry_menu_dispose;
  base_class->open = shell_entry_menu_open;
}

static void
shell_entry_menu_init (ShellEntryMenu *self)
{
}

static ShellEntryMenu *
shell_entry_menu_new (StEntry *entry)
{
  ShellEntryMenu *self = g_object_new (SHELL_TYPE_ENTRY_MENU,
                                       "source-actor", entry,
                                       "arrow-alignment", 0.0f,
                                       "arrow-side", ST_SIDE_TOP,
                                       NULL);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (self);
  ClutterActor *actor = shell_popup_menu_base_get_actor (base);
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());

  g_set_weak_pointer (&self->entry, entry);

  g_set_weak_pointer (&self->copy_item,
                      shell_popup_menu_base_add_action (base, _("Copy"), on_copy, self, NULL));
  g_set_weak_pointer (&self->paste_item,
                      shell_popup_menu_base_add_action (base, _("Paste"), on_paste, self, NULL));

  if (ST_IS_PASSWORD_ENTRY (entry))
    {
      g_set_weak_pointer (&self->password_item,
                          shell_popup_menu_base_add_action (base, "", on_toggle_password, self, NULL));
      g_object_bind_property (entry, "show-peek-icon", self->password_item, "visible",
                              G_BINDING_SYNC_CREATE);
    }

  if (ui_group)
    clutter_actor_add_child (ui_group, actor);
  clutter_actor_hide (actor);

  return self;
}

static void
set_alignment_at (StEntry *entry,
                  float    stage_x)
{
  ShellPopupMenu *menu = shell_entry_get_context_menu (entry);
  float width = clutter_actor_get_width (CLUTTER_ACTOR (entry));
  float x, y;

  if (width > 0 &&
      clutter_actor_transform_stage_point (CLUTTER_ACTOR (entry), stage_x, 0, &x, &y))
    shell_popup_menu_set_source_alignment (menu, x / width);
}

static void
on_click (ClutterClickGesture *gesture,
          StEntry             *entry)
{
  ShellPopupMenuBase *menu = SHELL_POPUP_MENU_BASE (shell_entry_get_context_menu (entry));
  graphene_point_t coords;

  if (shell_popup_menu_base_get_is_open (menu))
    {
      shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
      return;
    }

  if (clutter_press_gesture_get_button (CLUTTER_PRESS_GESTURE (gesture)) != CLUTTER_BUTTON_SECONDARY)
    return;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (gesture), &coords);
  set_alignment_at (entry, coords.x);
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
}

static void
on_popup_menu (StEntry *entry)
{
  ShellPopupMenu *menu = shell_entry_get_context_menu (entry);
  ClutterText *text = (st_entry_get_clutter_text (entry));
  float width = clutter_actor_get_width (CLUTTER_ACTOR (entry));
  float x, y, line_height;

  if (width > 0 &&
      clutter_text_position_to_coords (text, clutter_text_get_cursor_position (text),
                                       &x, &y, &line_height))
    shell_popup_menu_set_source_alignment (menu, x / width);

  shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (menu), SHELL_POPUP_ANIMATION_FULL);
}

static void
on_entry_destroy (StEntry *entry)
{
  ShellPopupMenu *menu = shell_entry_get_context_menu (entry);

  if (menu)
    shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (menu));

  g_object_set_qdata (G_OBJECT (entry), manager_quark, NULL);
  g_object_set_qdata (G_OBJECT (entry), menu_quark, NULL);
}

/**
 * shell_entry_add_context_menu:
 * @entry: a text entry
 * @action_mode: the keybindings allowed while the menu is open
 *
 * Gives @entry a Copy/Paste context menu; password entries also get
 * Show/Hide Text. Does nothing if @entry has one already.
 */
void
shell_entry_add_context_menu (StEntry         *entry,
                              ShellActionMode  action_mode)
{
  ShellEntryMenu *menu;
  ShellPopupMenuManager *manager;
  ClutterAction *click;

  g_return_if_fail (ST_IS_ENTRY (entry));

  if (!menu_quark)
    {
      menu_quark = g_quark_from_static_string ("shell-entry-menu");
      manager_quark = g_quark_from_static_string ("shell-entry-menu-manager");
    }

  if (g_object_get_qdata (G_OBJECT (entry), menu_quark))
    return;

  menu = shell_entry_menu_new (entry);
  g_object_set_qdata_full (G_OBJECT (entry), menu_quark, menu, g_object_unref);

  manager = shell_popup_menu_manager_new (action_mode);
  shell_popup_menu_manager_add_menu (manager, SHELL_POPUP_MENU_BASE (menu), -1);
  g_object_set_qdata_full (G_OBJECT (entry), manager_quark, manager, g_object_unref);

  click = clutter_click_gesture_new ();
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (click), TRUE);
  clutter_press_gesture_set_required_button (CLUTTER_PRESS_GESTURE (click), CLUTTER_BUTTON_SECONDARY);
  g_signal_connect_object (click, "recognize", G_CALLBACK (on_click), entry, 0);
  clutter_actor_add_action_full (CLUTTER_ACTOR (entry), "menu-click-gesture",
                                 CLUTTER_PHASE_CAPTURE, click);

  g_signal_connect (entry, "popup-menu", G_CALLBACK (on_popup_menu), NULL);
  g_signal_connect (entry, "destroy", G_CALLBACK (on_entry_destroy), NULL);
}

/**
 * shell_entry_get_context_menu:
 * @entry: a text entry
 *
 * Returns: (transfer none) (nullable): the menu added by
 *   shell_entry_add_context_menu()
 */
ShellPopupMenu *
shell_entry_get_context_menu (StEntry *entry)
{
  if (!menu_quark)
    return NULL;

  return g_object_get_qdata (G_OBJECT (entry), menu_quark);
}
