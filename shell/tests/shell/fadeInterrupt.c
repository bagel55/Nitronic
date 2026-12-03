/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Fades cut short by a new action must leave the new action in charge, as
 * GNOME's onComplete callbacks did (they ran only for a finished ease):
 *  - a dialog reopened while it fades out stays open and modal, and closes
 *    cleanly later; closing it on the cut-short fade left it hidden yet
 *    marked open, with the shell's keybindings stuck in modal mode
 *  - the workspace switcher popup shown again during its fade-out stays up
 */
#include <st/st.h>

#include "shell-action-modes.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-modal-dialog.h"
#include "shell-workspace-switcher-popup.h"
#include "test-util.h"

static gboolean
dialog_in_state (gpointer data)
{
  ShellModalDialog *dialog = data;
  ShellModalDialogState want = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (dialog), "want"));

  return shell_modal_dialog_get_state (dialog) == want;
}

static gboolean
wait_state (ShellModalDialog *dialog, ShellModalDialogState state)
{
  g_object_set_data (G_OBJECT (dialog), "want", GINT_TO_POINTER (state));
  return shell_automation_wait_for (dialog_in_state, dialog, 3000);
}

static gboolean
test_dialog (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ShellActionMode mode_before = shell_global_get_action_mode (global);
  g_autoptr (ShellModalDialog) dialog = NULL;

  dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, "destroy-on-close", FALSE, NULL);
  g_object_ref_sink (dialog);

  if (!shell_modal_dialog_open (dialog) || !wait_state (dialog, SHELL_MODAL_DIALOG_STATE_OPENED))
    return test_fail (error, "the dialog didn't open");

  shell_modal_dialog_close (dialog);
  shell_modal_dialog_open (dialog);   /* during the fade-out */
  shell_automation_sleep (400);

  test_expect_equal (error, shell_modal_dialog_get_state (dialog), SHELL_MODAL_DIALOG_STATE_OPENED,
                     "state after reopening mid-fade");
  if (!clutter_actor_is_visible (CLUTTER_ACTOR (dialog)))
    return test_fail (error, "the reopened dialog is hidden");
  test_expect_equal (error, shell_global_get_action_mode (global), SHELL_ACTION_MODE_SYSTEM_MODAL,
                     "action mode with the dialog open");

  shell_modal_dialog_close (dialog);
  if (!wait_state (dialog, SHELL_MODAL_DIALOG_STATE_CLOSED))
    return test_fail (error, "the dialog didn't close after reopening");
  test_expect_equal (error, shell_global_get_action_mode (global), mode_before,
                     "action mode after closing");

  clutter_actor_destroy (CLUTTER_ACTOR (dialog));
  return TRUE;
}

static gboolean
popup_fading (gpointer data)
{
  ClutterActor **weak = data;

  return *weak == NULL || clutter_actor_get_opacity (*weak) < 255;
}

static gboolean
test_switcher_popup (GError **error)
{
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
  ShellWorkspaceSwitcherPopup *popup = shell_workspace_switcher_popup_new (ui_group);
  ShellWorkspaceSwitcherPopup *weak = popup;

  g_object_add_weak_pointer (G_OBJECT (popup), (gpointer *) &weak);

  shell_workspace_switcher_popup_display (popup, 0);
  /* Its display timeout is 600 ms, then a 100 ms fade: land in the fade,
   * however loaded the machine is */
  if (!shell_automation_wait_for (popup_fading, &weak, 3000) || !weak)
    return test_fail (error, "the popup was gone before it could be shown again");
  shell_workspace_switcher_popup_display (popup, 0);
  shell_automation_sleep (200);

  if (!weak)
    return test_fail (error, "the popup was destroyed although it was shown again");
  if (!clutter_actor_is_visible (CLUTTER_ACTOR (popup)) ||
      clutter_actor_get_opacity (CLUTTER_ACTOR (popup)) != 255)
    return test_fail (error, "the popup shown again isn't fully visible");

  /* and it goes away on its own afterwards */
  shell_automation_sleep (1200);
  if (weak)
    {
      g_object_remove_weak_pointer (G_OBJECT (popup), (gpointer *) &weak);
      clutter_actor_destroy (CLUTTER_ACTOR (popup));
      return test_fail (error, "the popup stayed after its timeout");
    }

  return TRUE;
}


gboolean
nitronic_shell_test_run (GError **error)
{
  StSettings *settings = st_settings_get ();
  gboolean enabled, lifted = FALSE, ok;

  /* Software rendering (the headless session) inhibits animations, which
   * would make every fade instant and these tests vacuous: lift it */
  g_object_get (settings, "enable-animations", &enabled, NULL);
  if (!enabled)
    {
      st_settings_uninhibit_animations (settings);
      lifted = TRUE;
      g_object_get (settings, "enable-animations", &enabled, NULL);
    }

  ok = enabled ? test_dialog (error) && test_switcher_popup (error)
               : test_fail (error, "animations are turned off; the fades can't be interrupted");

  if (lifted)
    st_settings_inhibit_animations (settings);
  return ok;
}
