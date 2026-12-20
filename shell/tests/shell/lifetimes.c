/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Objects that outlive, or die inside, the calls that use them, found reading
 * the port against GNOME's JavaScript (where the garbage collector kept them
 * alive):
 *  - the keyboard-shortcut inhibit dialog, whose last reference the
 *    compositor drops inside its "response" emission: answering it crashed
 *    the shell (setting a shortcut in Settings, Allow for a VM viewer)
 *  - the Alt+F6 window cycler, which unreffed the focused app it borrowed
 *    from the window tracker: a few presses freed the app under the tracker
 *  - a submenu item removed from its section, which left its submenu's
 *    actors behind in the menu (memory grew with IBus property menus)
 *  - the tablet pad OSD, whose destroy closed its action editor again on the
 *    second destroy run, after the editor had been freed with the OSD's
 *    children (closing the OSD, unplugging the pad or switching pads), and
 *    popped its modal after shell_global_push_modal ()'s destroy handler
 *    had, which reset the action mode under any modal above it
 *  - modals popped from a destroy vfunc, which runs after
 *    shell_global_push_modal ()'s own destroy handler (GNOME's JS handlers
 *    ran first): Alt+Tab held while a system dialog opened popped its grab
 *    twice and left the dialog with no focus and every shortcut working
 *    behind it; an open app folder whose folder is removed must close
 *    cleanly too (its icon leaves the grid, and pops the folder down, before
 *    it is destroyed)
 * Run under the sanitizer build, these fail at the line that frees too early. */
#include <clutter/clutter.h>

#include "shell-action-modes.h"
#include "shell-global.h"
#include "shell-modal-dialog.h"
#include "shell-overview.h"
#include "shell-pad-osd.h"
#include "shell-popup-menu.h"
#include "shell-system-dialogs.h"
#include "shell-window-tracker.h"
#include "test-util.h"

#define FOLDER_ID "nitronic-lifetimes"
#define FOLDER_APPS { "nitronic-lifetimes-a.desktop", "nitronic-lifetimes-b.desktop" }

static ClutterVirtualInputDevice *keyboard;

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  /* Virtual keys reach the shell through the backend's input thread, which
   * no main loop condition can see: give each one time to land */
  shell_automation_sleep (100);
}

static void
tap (guint keyval)
{
  key (keyval, TRUE);
  key (keyval, FALSE);
  shell_automation_wait_leisure ();
}

static gboolean
has_focus_window (gpointer data)
{
  return meta_display_get_focus_window (shell_global_get_display (shell_global_get ())) != NULL;
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

/* The session starts in the overview, where no window has focus */
static void
focus_top_window (ShellGlobal *global)
{
  GList *actors = shell_global_get_window_actors (global);
  GList *last = g_list_last (actors);

  if (last)
    meta_window_activate (meta_window_actor_get_meta_window (last->data),
                          shell_global_get_current_time (global));
  g_list_free (actors);
}

/* The compositor's handler (meta-wayland-inhibit-shortcuts-dialog.c) drops
 * the dialog inside the emission */
static void
on_response (MetaInhibitShortcutsDialog         *dialog,
             MetaInhibitShortcutsDialogResponse  response,
             gpointer                            data)
{
  int *responses = data;

  (*responses)++;
  g_object_unref (dialog);
}

static gboolean
test_inhibit_dialog (MetaWindow *window, GError **error)
{
  MetaInhibitShortcutsDialog *dialog = shell_inhibit_shortcuts_dialog_new (window);
  int responses = 0;

  g_signal_connect (dialog, "response", G_CALLBACK (on_response), &responses);
  meta_inhibit_shortcuts_dialog_show (dialog);
  shell_automation_wait_leisure ();

  tap (CLUTTER_KEY_Return);   /* Allow is the default button */
  shell_automation_wait_leisure ();

  if (responses != 1)
    {
      /* Still open: answer it so the run can go on */
      if (responses == 0)
        tap (CLUTTER_KEY_Escape);
      return test_fail (error, "the inhibit dialog answered %d times to one Allow", responses);
    }
  return TRUE;
}

static gboolean
test_cycler (GError **error)
{
  ShellApp *app = shell_window_tracker_get_focus_app (shell_window_tracker_get_default ());
  guint before;

  if (!app)
    return test_fail (error, "no focused app to cycle");

  g_object_ref (app);
  before = G_OBJECT (app)->ref_count;

  for (int i = 0; i < 6; i++)
    {
      key (CLUTTER_KEY_Alt_L, TRUE);
      tap (CLUTTER_KEY_F6);
      key (CLUTTER_KEY_Alt_L, FALSE);
      shell_automation_wait_leisure ();
    }

  if (G_OBJECT (app)->ref_count < before)
    {
      guint after = G_OBJECT (app)->ref_count;
      g_object_unref (app);
      return test_fail (error, "Alt+F6 took references from the focused app (%u before, %u after)",
                        before, after);
    }
  g_object_unref (app);
  return TRUE;
}

static gboolean
test_submenu_removed (GError **error)
{
  ShellPopupMenuSection *section = shell_popup_menu_section_new ();
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (section);
  ShellPopupSubMenuMenuItem *item = shell_popup_sub_menu_menu_item_new ("Engine properties", FALSE);
  StBoxLayout *box = shell_popup_menu_base_get_box (base);
  int left;

  g_object_ref_sink (section);
  shell_popup_menu_base_add_menu_item (base, G_OBJECT (item), -1);
  shell_popup_menu_base_remove_all (base);
  left = clutter_actor_get_n_children (CLUTTER_ACTOR (box));

  shell_popup_menu_base_destroy (base);
  g_object_unref (section);

  if (left != 0)
    return test_fail (error, "removing a submenu item left %d actors in its section", left);
  return TRUE;
}

static int pad_osd_closed;

static void
on_pad_osd_closed (void)
{
  pad_osd_closed++;
}

static gboolean
test_pad_osd (ClutterSeat *seat, GError **error)
{
  g_autoptr (ClutterInputDevice) pad = g_object_new (CLUTTER_TYPE_INPUT_DEVICE,
                                                     "name", "Test pad",
                                                     "device-type", CLUTTER_PAD_DEVICE,
                                                     "seat", seat,
                                                     "n-buttons", 4,
                                                     NULL);
  g_autoptr (GSettings) settings =
    g_settings_new_with_path ("org.gnome.desktop.peripherals.tablet",
                              "/org/gnome/desktop/peripherals/tablets/nitronic-test/");
  ShellGlobal *global = shell_global_get ();
  /* a modal under the OSD's, whose action mode must survive the OSD */
  ClutterGrab *outer = shell_global_push_modal (global, CLUTTER_ACTOR (shell_global_get_stage (global)),
                                                SHELL_ACTION_MODE_SYSTEM_MODAL);
  ShellPadOsd *osd = shell_pad_osd_new (pad, settings, NULL, FALSE, 0);
  guint mode;

  g_signal_connect (osd, "closed", G_CALLBACK (on_pad_osd_closed), NULL);
  shell_automation_wait_leisure ();
  /* Destroy runs twice: once here, once when the last reference goes */
  clutter_actor_destroy (CLUTTER_ACTOR (osd));
  shell_automation_wait_leisure ();
  mode = shell_global_get_action_mode (global);
  shell_global_pop_modal (global, outer);

  if (pad_osd_closed != 1)
    return test_fail (error, "the pad OSD emitted closed %d times", pad_osd_closed);
  if (mode != SHELL_ACTION_MODE_SYSTEM_MODAL)
    return test_fail (error, "closing the pad OSD left action mode %u under a system modal", mode);
  return TRUE;
}

static ClutterActor *
find_actor (ClutterActor *actor, GType type)
{
  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found;

      if (G_TYPE_CHECK_INSTANCE_TYPE (child, type) && clutter_actor_is_mapped (child))
        return child;
      if ((found = find_actor (child, type)))
        return found;
    }
  return NULL;
}

static gboolean
folder_icon_shown (gpointer data)
{
  return find_actor (data, g_type_from_name ("ShellFolderIcon")) != NULL;
}

static gboolean
modal_count_is (gpointer data)
{
  return shell_global_get_modal_count (shell_global_get ()) == GPOINTER_TO_UINT (data);
}

/* Whether the stage's key focus is @actor or inside it */
static gboolean
focus_in (ClutterActor *actor)
{
  ClutterActor *focus = clutter_stage_get_key_focus (shell_global_get_stage (shell_global_get ()));

  return focus && clutter_actor_contains (actor, focus);
}

/* An open folder whose folder is removed: the icon leaves the grid, which
 * pops the folder down, then is destroyed with the folder dialog. The
 * dialog's destroy vfunc pops its grab only if still open, which is what a
 * still-mapped icon's destroy (the grid's teardown) would reach */
static gboolean
test_folder_icon_removed (ClutterActor *stage, GError **error)
{
  ShellGlobal *global = shell_global_get ();
  g_autoptr (GSettings) folders = g_settings_new ("org.gnome.desktop.app-folders");
  ClutterActor *icon, *focus;
  guint modals, mode;

  shell_overview_show_apps (shell_overview_get_default ());
  if (!shell_automation_wait_for (folder_icon_shown, stage, 10000))
    return test_fail (error, "the app grid showed no folder icon");
  shell_automation_wait_leisure ();

  modals = shell_global_get_modal_count (global);
  focus = clutter_stage_get_key_focus (CLUTTER_STAGE (stage));
  icon = find_actor (stage, g_type_from_name ("ShellFolderIcon"));
  g_signal_emit_by_name (icon, "clicked", 1);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals + 1), 5000))
    return test_fail (error, "clicking the folder icon opened no folder");
  shell_automation_wait_leisure ();

  g_settings_set_strv (folders, "folder-children", NULL);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals), 5000))
    return test_fail (error, "the folder stayed open after its folder was removed");
  shell_automation_wait_leisure ();

  mode = shell_global_get_action_mode (global);
  if (mode != SHELL_ACTION_MODE_OVERVIEW)
    return test_fail (error, "removing an open folder left action mode %u in the overview", mode);
  if (clutter_stage_get_key_focus (CLUTTER_STAGE (stage)) != focus)
    return test_fail (error, "removing an open folder didn't give the focus back");
  return TRUE;
}

static gboolean
switcher_modal (gpointer data)
{
  ShellGlobal *global = shell_global_get ();

  return shell_global_get_modal_count (global) == 1 &&
         shell_global_get_action_mode (global) == SHELL_ACTION_MODE_NONE;
}

/* Alt+Tab held while a system dialog (polkit, end session) opens: the
 * switcher closes itself on system-modal-opened, from its destroy vfunc */
static gboolean
test_switcher_under_dialog (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ShellModalDialog *dialog;
  guint mode, modals;
  gboolean focused;

  key (CLUTTER_KEY_Alt_L, TRUE);
  tap (CLUTTER_KEY_Tab);
  if (!shell_automation_wait_for (switcher_modal, NULL, 2000))
    {
      key (CLUTTER_KEY_Alt_L, FALSE);
      return test_fail (error, "Alt+Tab took no modal");
    }

  dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, NULL);
  shell_modal_dialog_open (dialog);
  shell_automation_wait_leisure ();
  mode = shell_global_get_action_mode (global);
  modals = shell_global_get_modal_count (global);
  focused = focus_in (CLUTTER_ACTOR (dialog));

  shell_modal_dialog_close (dialog);
  key (CLUTTER_KEY_Alt_L, FALSE);
  shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (0), 5000);
  shell_automation_wait_leisure ();

  if (modals != 1)
    return test_fail (error, "a system dialog over Alt+Tab left %u modals, not the dialog's alone", modals);
  if (mode != SHELL_ACTION_MODE_SYSTEM_MODAL)
    return test_fail (error, "a system dialog over Alt+Tab left action mode %u", mode);
  if (!focused)
    return test_fail (error, "a system dialog over Alt+Tab lost the key focus");
  if (shell_global_get_action_mode (global) != SHELL_ACTION_MODE_NORMAL)
    return test_fail (error, "closing the dialog left action mode %u", shell_global_get_action_mode (global));
  return TRUE;
}

/* A folder of two apps of the module's own, there from startup */
G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autofree char *dir = g_build_filename (g_get_user_data_dir (), "applications", NULL);
  const char *apps[] = FOLDER_APPS;
  const char *children[] = { FOLDER_ID, NULL };
  const char *folder_apps[] = { apps[0], apps[1], NULL };
  g_autoptr (GSettings) folders = g_settings_new ("org.gnome.desktop.app-folders");
  g_autoptr (GSettings) folder =
    g_settings_new_with_path ("org.gnome.desktop.app-folders.folder",
                              "/org/gnome/desktop/app-folders/folders/" FOLDER_ID "/");

  g_mkdir_with_parents (dir, 0755);
  for (guint i = 0; i < G_N_ELEMENTS (apps); i++)
    {
      g_autofree char *path = g_build_filename (dir, apps[i], NULL);
      g_autofree char *entry = g_strdup_printf ("[Desktop Entry]\nType=Application\nName=Lifetimes %u\nExec=true\n", i);

      g_file_set_contents (path, entry, -1, NULL);
    }
  g_settings_set_string (folder, "name", "Lifetimes");
  g_settings_set_strv (folder, "apps", folder_apps);
  g_settings_set_strv (folders, "folder-children", children);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (global)))));
  MetaWindow *window;
  gboolean ok;

  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);

  shell_automation_create_test_window (640, 480, FALSE, FALSE, TRUE, FALSE);
  shell_automation_create_test_window (400, 300, FALSE, FALSE, TRUE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_wait_leisure ();
  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_for (overview_hidden, NULL, 5000);
  if (!test_folder_icon_removed (CLUTTER_ACTOR (shell_global_get_stage (global)), error))
    {
      g_clear_object (&keyboard);
      shell_automation_destroy_test_windows ();
      return FALSE;
    }
  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_for (overview_hidden, NULL, 5000);
  focus_top_window (global);
  if (!shell_automation_wait_for (has_focus_window, NULL, 5000))
    {
      g_clear_object (&keyboard);
      return test_fail (error, "no test window took focus");
    }
  window = meta_display_get_focus_window (shell_global_get_display (global));

  ok = test_submenu_removed (error) &&
       test_pad_osd (seat, error) &&
       test_cycler (error) &&
       test_switcher_under_dialog (error) &&
       test_inhibit_dialog (window, error);

  shell_automation_destroy_test_windows ();
  g_clear_object (&keyboard);
  return ok;
}
