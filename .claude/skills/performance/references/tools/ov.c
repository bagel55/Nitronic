#include <glib.h>
#include <gmodule.h>
#include <stdlib.h>
typedef struct _ShellOverview ShellOverview;
ShellOverview *shell_overview_get_default (void);
void shell_overview_show (ShellOverview *);
void shell_overview_hide (ShellOverview *);
void shell_automation_sleep (guint ms);
void shell_automation_wait_leisure (void);
G_MODULE_EXPORT __attribute__((noinline)) void idle_window_open (void) { __asm__ volatile(""); }
G_MODULE_EXPORT __attribute__((noinline)) void idle_window_close (void) { __asm__ volatile(""); }
G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellOverview *o = shell_overview_get_default ();
  shell_automation_wait_leisure ();
  shell_automation_sleep (30000);
  /* warm: first open builds what's lazy */
  shell_overview_show (o); shell_automation_sleep (2000); shell_overview_hide (o); shell_automation_sleep (2000);
  g_printerr ("OV-START\n");
  idle_window_open ();
  for (int i = 0; i < 3; i++)
    { shell_overview_show (o); shell_automation_sleep (2000); shell_overview_hide (o); shell_automation_sleep (2000); }
  idle_window_close ();
  g_printerr ("OV-END\n");
  shell_automation_sleep (1000);
  return TRUE;
}
