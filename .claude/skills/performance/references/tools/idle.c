#include <glib.h>
#include <gmodule.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
void shell_automation_sleep (guint ms);
void shell_automation_wait_leisure (void);
G_MODULE_EXPORT __attribute__((noinline)) void idle_window_open (void) { __asm__ volatile(""); }
G_MODULE_EXPORT __attribute__((noinline)) void idle_window_close (void) { __asm__ volatile(""); }
G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  const char *s = g_getenv ("IDLE_SECONDS");
  const char *pf = g_getenv ("IDLE_PIDFILE");
  shell_automation_wait_leisure ();
  { const char *st = g_getenv ("IDLE_SETTLE"); shell_automation_sleep ((st ? atoi (st) : 5) * 1000); }
  if (pf) { FILE *f = fopen (pf, "w"); fprintf (f, "%d\n", getpid ()); fclose (f); }
  g_printerr ("IDLE-START\n");
  idle_window_open ();
  shell_automation_sleep ((s ? atoi (s) : 90) * 1000);
  idle_window_close ();
  g_printerr ("IDLE-END\n");
  return TRUE;
}
