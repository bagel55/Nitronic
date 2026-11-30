/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

#define _GNU_SOURCE

#include "config.h"

#if defined (HAVE_MALLINFO) || defined (HAVE_MALLINFO2)
#include <malloc.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <execinfo.h>
#endif

#include <clutter/clutter.h>
#include <glib-unix.h>
#include <glib/gi18n-lib.h>
#include <girepository/girepository.h>
#include <meta/meta-context.h>
#include <meta/meta-plugin.h>
#include <meta/prefs.h>
#include <atk-bridge.h>
#include <link.h>

#ifdef HAVE_EXE_INTROSPECTION
#include <dlfcn.h>
#include <elf.h>
#endif

#include "shell-global.h"
#include "shell-session-mode.h"
#include "shell-automation-private.h"
#include "shell-global-private.h"
#include "shell-main-private.h"
#include "shell-perf-log.h"
#include "st.h"

extern GType gnome_shell_plugin_get_type (void);

#define SHELL_DBUS_SERVICE "org.gnome.Shell"

#define WM_NAME "GNOME Shell"
#define GNOME_WM_KEYBINDINGS "Mutter,GNOME Shell"

static gboolean is_gdm_mode = FALSE;
static char *session_mode = NULL;
static int caught_signal = 0;
static gboolean force_animations = FALSE;
static char *automation_module_path = NULL;

#define DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER 1
#define DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER 4

enum {
  SHELL_DEBUG_BACKTRACE_WARNINGS = 1,
  SHELL_DEBUG_BACKTRACE_SEGFAULTS = 2,
};
static int _shell_debug;
static gboolean _tracked_signals[NSIG] = { 0 };
static GThread *main_thread;

static void
shell_dbus_acquire_name (GDBusProxy  *bus,
                         guint32      request_name_flags,
                         guint32     *request_name_result,
                         const gchar *name,
                         gboolean     fatal)
{
  GError *error = NULL;
  GVariant *request_name_variant;

  if (!(request_name_variant = g_dbus_proxy_call_sync (bus,
                                                       "RequestName",
                                                       g_variant_new ("(su)", name, request_name_flags),
                                                       0, /* call flags */
                                                       -1, /* timeout */
                                                       NULL, /* cancellable */
                                                       &error)))
    {
      g_printerr ("failed to acquire %s: %s\n", name, error->message);
      g_clear_error (&error);
      if (!fatal)
        return;
      exit (1);
    }
  g_variant_get (request_name_variant, "(u)", request_name_result);
  g_variant_unref (request_name_variant);
}

static void
shell_dbus_init ()
{
  GDBusConnection *session;
  GDBusProxy *bus;
  GError *error = NULL;
  guint32 request_name_flags;
  guint32 request_name_result;

  session = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);

  if (error) {
    g_printerr ("Failed to connect to session bus: %s\n", error->message);
    exit (1);
  }

  bus = g_dbus_proxy_new_sync (session,
                               G_DBUS_PROXY_FLAGS_NONE,
                               NULL, /* interface info */
                               "org.freedesktop.DBus",
                               "/org/freedesktop/DBus",
                               "org.freedesktop.DBus",
                               NULL, /* cancellable */
                               &error);

  if (!bus)
    {
      g_printerr ("Failed to get a session bus proxy: %s\n", error->message);
      exit (1);
    }

  request_name_flags = G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT;

  shell_dbus_acquire_name (bus,
                           request_name_flags,
                           &request_name_result,
                           SHELL_DBUS_SERVICE, TRUE);
  if (!(request_name_result == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER
        || request_name_result == DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER))
    {
      g_printerr (SHELL_DBUS_SERVICE " already exists on bus\n");
      exit (1);
    }

  g_object_unref (bus);
  g_object_unref (session);
}

#ifdef HAVE_EXE_INTROSPECTION
static void
maybe_add_rpath_introspection_paths (GIRepository *repo)
{
  ElfW (Dyn) *dyn;
  ElfW (Dyn) *rpath = NULL;
  ElfW (Dyn) *runpath = NULL;
  const char *strtab = NULL;
  g_auto (GStrv) paths = NULL;
  g_autofree char *exe_dir = NULL;
  GStrv str;
  Dl_info dl_info;
  struct link_map *link_map = NULL;

  for (dyn = _DYNAMIC; dyn->d_tag != DT_NULL; dyn++)
    {
      if (dyn->d_tag == DT_RPATH)
        rpath = dyn;
      else if (dyn->d_tag == DT_RUNPATH)
        runpath = dyn;
      else if (dyn->d_tag == DT_STRTAB)
        strtab = (const char *) dyn->d_un.d_val;
    }

  if ((!rpath && !runpath) || !strtab)
    return;

  if (dladdr1 (_DYNAMIC, &dl_info, (void **) &link_map, RTLD_DL_LINKMAP))
    {
      /* Sanity check */
      g_return_if_fail ((void *) _DYNAMIC == (void *) link_map->l_ld);

      /* strtab should be at an offset above our load address. If it's not
       * then this is a special architecture (riscv, mips) that has a
       * readonly _DYNAMIC section that's not relocated. So in that case
       * strtab is currently an offset rather than an address. Let's make it
       * an address...
       */
      if (strtab < (const char *) link_map->l_addr)
        strtab += link_map->l_addr;
    }

  if (rpath)
    paths = g_strsplit (strtab + rpath->d_un.d_val, ":", -1);
  else
    paths = g_strsplit (strtab + runpath->d_un.d_val, ":", -1);

  if (!paths)
    return;

  for (str = paths; *str; str++)
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (GString) rpath_dir = NULL;

      if (!strstr (*str, "$ORIGIN"))
        continue;

      if (!exe_dir)
        {
          g_autofree char *exe_path = NULL;

          exe_path = g_file_read_link ("/proc/self/exe", &error);
          if (!exe_path)
            {
              g_warning ("Failed to find directory of executable: %s",
                         error->message);
              return;
            }

          exe_dir = g_path_get_dirname (exe_path);
        }

      rpath_dir = g_string_new (*str);
      g_string_replace (rpath_dir, "$ORIGIN", exe_dir, 0);

      g_debug ("Prepending RPATH directory '%s' "
               "to introsepciton library search path",
               rpath_dir->str);
      gi_repository_prepend_search_path (repo, rpath_dir->str);
      gi_repository_prepend_library_path (repo, rpath_dir->str);
    }
}
#endif /* HAVE_EXE_INTROSPECTION */

static void
shell_introspection_init (void)
{
  g_autoptr (GIRepository) repo = NULL;

  repo = gi_repository_dup_default ();

  gi_repository_prepend_search_path (repo, MUTTER_TYPELIB_DIR);
  gi_repository_prepend_search_path (repo, SHELL_TYPELIB_DIR);

  /* We need to explicitly add the directories where the private libraries are
   * installed to the GIR's library path, so that they can be found at runtime
   * when linking using DT_RUNPATH (instead of DT_RPATH), which is the default
   * for some linkers (e.g. gold) and in some distros (e.g. Debian).
   */
  gi_repository_prepend_library_path (repo, MUTTER_TYPELIB_DIR);
  gi_repository_prepend_library_path (repo, GNOME_SHELL_PKGLIBDIR);

#ifdef HAVE_EXE_INTROSPECTION
  maybe_add_rpath_introspection_paths (repo);
#endif
}

static void
malloc_statistics_callback (ShellPerfLog *perf_log,
                            gpointer      data)
{
#if defined (HAVE_MALLINFO) || defined (HAVE_MALLINFO2)
#ifdef HAVE_MALLINFO2
  struct mallinfo2 info = mallinfo2 ();
#else
  struct mallinfo info = mallinfo ();
#endif

  shell_perf_log_update_statistic_i (perf_log,
                                     "malloc.arenaSize",
                                     info.arena);
  shell_perf_log_update_statistic_i (perf_log,
                                     "malloc.mmapSize",
                                     info.hblkhd);
  shell_perf_log_update_statistic_i (perf_log,
                                     "malloc.usedSize",
                                     info.uordblks);
#endif /* defined (HAVE_MALLINFO) || defined (HAVE_MALLINFO2) */
}

static void
shell_perf_log_init (void)
{
  ShellPerfLog *perf_log = shell_perf_log_get_default ();

  /* For probably historical reasons, mallinfo() defines the returned values,
   * even those in bytes as int, not size_t. We're determined not to use
   * more than 2G of malloc'ed memory, so are OK with that.
   */
  shell_perf_log_define_statistic (perf_log,
                                   "malloc.arenaSize",
                                   "Amount of memory allocated by malloc() with brk(), in bytes",
                                   "i");
  shell_perf_log_define_statistic (perf_log,
                                   "malloc.mmapSize",
                                   "Amount of memory allocated by malloc() with mmap(), in bytes",
                                   "i");
  shell_perf_log_define_statistic (perf_log,
                                   "malloc.usedSize",
                                   "Amount of malloc'ed memory currently in use",
                                   "i");

  shell_perf_log_add_statistics_callback (perf_log,
                                          malloc_statistics_callback,
                                          NULL, NULL);
}

static void
shell_a11y_init (void)
{
  if (clutter_get_accessibility_enabled () == FALSE)
    {
      g_warning ("Accessibility: clutter has no accessibility enabled"
                 " skipping the atk-bridge load");
    }
  else
    {
      atk_bridge_adaptor_init (NULL, NULL);
    }
}

static void
shell_init_debug (const char *debug_env)
{
  static const GDebugKey keys[] = {
    { "backtrace-warnings", SHELL_DEBUG_BACKTRACE_WARNINGS },
    { "backtrace-segfaults", SHELL_DEBUG_BACKTRACE_SEGFAULTS },
  };

  _shell_debug = g_parse_debug_string (debug_env, keys,
                                       G_N_ELEMENTS (keys));
}

/* The C stack, on standard error; safe in a signal handler. */
static void
dump_stack (void)
{
#ifdef __GLIBC__
  void *frames[64];
  int n_frames = backtrace (frames, G_N_ELEMENTS (frames));

  backtrace_symbols_fd (frames, n_frames, STDERR_FILENO);
#endif
}

static GLogWriterOutput
default_log_writer (GLogLevelFlags   log_level,
                    const GLogField *fields,
                    gsize            n_fields,
                    gpointer         user_data)
{
  GLogWriterOutput output;

  output = g_log_writer_default (log_level, fields, n_fields, user_data);

  if ((_shell_debug & SHELL_DEBUG_BACKTRACE_WARNINGS) &&
      ((log_level & G_LOG_LEVEL_CRITICAL) ||
       (log_level & G_LOG_LEVEL_WARNING)) &&
      g_thread_self () == main_thread)
    {
      dump_stack ();
    }

  return output;
}

static void
dump_stack_alarm_sigaction (int signo)
{
  g_log_set_writer_func (g_log_writer_default, NULL, NULL);
  g_warning ("Failed to dump the stack, got stuck");
  g_log_set_writer_func (default_log_writer, NULL, NULL);

  raise (caught_signal);
}

static void
dump_stack_on_signal_handler (int signo)
{
  struct sigaction sa = { .sa_handler = dump_stack_alarm_sigaction };
  gsize i;

  /* Ignore all the signals starting this point, a part the one we'll raise
   * (which is implicitly ignored here through SA_RESETHAND), this is needed
   * not to get this handler being called by other signals that we were
   * tracking and that might be emitted by code called starting from now.
   */
  for (i = 0; i < G_N_ELEMENTS (_tracked_signals); ++i)
    {
      if (_tracked_signals[i] && i != signo)
        signal (i, SIG_IGN);
    }

  /* Waiting at least 5 seconds for the dumpstack, if it fails, we raise the error */
  caught_signal = signo;
  sigemptyset (&sa.sa_mask);
  sigaction (SIGALRM, &sa, NULL);

  alarm (5);
  dump_stack ();
  alarm (0);

  raise (signo);
}

static void
dump_stack_on_signal (int signo)
{
  struct sigaction sa = {
    .sa_flags   = SA_RESETHAND | SA_NODEFER,
    .sa_handler = dump_stack_on_signal_handler,
  };

  sigemptyset (&sa.sa_mask);

  sigaction (signo, &sa, NULL);
  _tracked_signals[signo] = TRUE;
}

/* Slows animations down, for debugging them. */
static void
slow_down_from_environment (void)
{
  const char *factor_env = g_getenv ("NITRONIC_SHELL_SLOWDOWN_FACTOR");
  double factor;

  /* GNOME's name */
  if (!factor_env)
    factor_env = g_getenv ("GNOME_SHELL_SLOWDOWN_FACTOR");
  if (!factor_env)
    return;

  factor = g_ascii_strtod (factor_env, NULL);
  if (factor > 0.0)
    st_settings_set_slow_down_factor (st_settings_get (), factor);
}

static gboolean
list_modes (const char  *option_name,
            const char  *value,
            gpointer     data,
            GError     **error)
{
  shell_session_mode_list_modes ();
  exit (0);
}

static gboolean
print_version (const gchar    *option_name,
               const gchar    *value,
               gpointer        data,
               GError        **error)
{
  g_print ("GNOME Shell %s\n", VERSION);
  exit (0);
}

GOptionEntry gnome_shell_options[] = {
  {
    "version", 0, G_OPTION_FLAG_NO_ARG, G_OPTION_ARG_CALLBACK,
    print_version,
    N_("Print version"),
    NULL
  },
  {
    "gdm-mode", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE,
    &is_gdm_mode,
    N_("Mode used by GDM for login screen"),
    NULL
  },
  {
    "mode", 0, 0, G_OPTION_ARG_STRING,
    &session_mode,
    N_("Use a specific mode, e.g. “gdm” for login screen"),
    "MODE"
  },
  {
    "list-modes", 0, G_OPTION_FLAG_NO_ARG, G_OPTION_ARG_CALLBACK,
    list_modes,
    N_("List possible modes"),
    NULL
  },
  {
    "force-animations", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
    &force_animations,
    N_("Force animations to be enabled"),
    NULL
  },
  {
    "automation-module", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_FILENAME,
    &automation_module_path,
    "",
    NULL
  },
  { NULL }
};

static gboolean
on_sigterm (gpointer user_data)
{
  MetaContext *context = META_CONTEXT (user_data);

  meta_context_terminate (context);

  return G_SOURCE_REMOVE;
}

static void
init_signal_handlers (MetaContext *context)
{
  struct sigaction act = { 0 };
  sigset_t empty_mask;

  sigemptyset (&empty_mask);
  act.sa_handler = SIG_IGN;
  act.sa_mask = empty_mask;
  act.sa_flags = 0;
  if (sigaction (SIGPIPE,  &act, NULL) < 0)
    g_warning ("Failed to register SIGPIPE handler: %s", g_strerror (errno));
#ifdef SIGXFSZ
  if (sigaction (SIGXFSZ,  &act, NULL) < 0)
    g_warning ("Failed to register SIGXFSZ handler: %s", g_strerror (errno));
#endif

  g_unix_signal_add (SIGINT, on_sigterm, context);
  g_unix_signal_add (SIGTERM, on_sigterm, context);
}

static void
change_to_home_directory (void)
{
  const char *home_dir;

  home_dir = g_get_home_dir ();
  if (!home_dir)
    return;

  if (chdir (home_dir) < 0)
    g_warning ("Could not change to home directory %s", home_dir);
}

/* The descriptions of the D-Bus interfaces the shell talks to, which C code
 * looks up with shell_util_lookup_dbus_interface() */
static void
load_dbus_interfaces (void)
{
  const char *datadir = g_getenv ("NITRONIC_SHELL_DATADIR");
  g_autofree char *path = NULL;
  g_autoptr (GError) error = NULL;
  GResource *resource;

  if (!datadir)
    datadir = NITRONIC_SHELL_DATADIR;

  path = g_build_filename (datadir, "nitronic-shell-dbus-interfaces.gresource", NULL);
  resource = g_resource_load (path, &error);
  if (!resource)
    {
      g_warning ("Failed to load D-Bus interfaces: %s", error->message);
      return;
    }

  /* registered for the life of the process */
  g_resources_register (resource);
}

int
main (int argc, char **argv)
{
  g_autoptr (MetaContext) context = NULL;
  g_autofree char *cwd = NULL;
  GError *error = NULL;
  int ecode = EXIT_SUCCESS;

  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);

  main_thread = g_thread_self ();

  context = meta_create_context (WM_NAME);
  meta_context_add_option_entries (context, gnome_shell_options,
                                   GETTEXT_PACKAGE);
  meta_context_add_option_group (context, gi_repository_get_option_group ());

  session_mode = (char *) g_getenv ("GNOME_SHELL_SESSION_MODE");

  if (!meta_context_configure (context, &argc, &argv, &error))
    {
      g_printerr ("Failed to configure: %s\n", error->message);
      return EXIT_FAILURE;
    }

  meta_context_set_plugin_gtype (context, gnome_shell_plugin_get_type ());
  meta_context_set_gnome_wm_keybindings (context, GNOME_WM_KEYBINDINGS);

  init_signal_handlers (context);
  cwd = g_get_current_dir ();
  change_to_home_directory ();

  if (session_mode == NULL)
    session_mode = is_gdm_mode ? (char *)"gdm" : (char *)"user";

  dump_stack_on_signal (SIGABRT);
  dump_stack_on_signal (SIGFPE);
  dump_stack_on_signal (SIGIOT);
  dump_stack_on_signal (SIGTRAP);

  if ((_shell_debug & SHELL_DEBUG_BACKTRACE_SEGFAULTS))
    {
      dump_stack_on_signal (SIGBUS);
      dump_stack_on_signal (SIGSEGV);
    }

  if (automation_module_path)
    {
      g_autoptr (GFile) module = g_file_new_for_commandline_arg_and_cwd (automation_module_path, cwd);

      if (!_shell_automation_load (module, &error))
        {
          g_printerr ("%s\n", error->message);
          return EXIT_FAILURE;
        }
    }

  load_dbus_interfaces ();

  _shell_global_init ("session-mode", session_mode,
                      "force-animations", force_animations,
                      NULL);

  if (!meta_context_setup (context, &error))
    {
      g_printerr ("Failed to setup: %s\n", error->message);
      return EXIT_FAILURE;
    }

  shell_init_debug (g_getenv ("SHELL_DEBUG"));

  shell_dbus_init ();
  shell_a11y_init ();
  shell_perf_log_init ();
  shell_introspection_init ();

  /* Ensure the GNOME Shell cursor implementation registers itself as
   * a GIO extension.
   */
  g_type_ensure (ST_TYPE_CURSOR);

  g_log_set_writer_func (default_log_writer, NULL, NULL);

  slow_down_from_environment ();

  meta_context_raise_rlimit_nofile (context, NULL);

  if (!meta_context_start (context, &error))
    {
      g_printerr ("Nitronic Shell failed to start: %s\n", error->message);
      return EXIT_FAILURE;
    }

  _shell_main_queue_start ();

  if (!meta_context_run_main_loop (context, &error))
    {
      g_printerr ("Nitronic Shell terminated with an error: %s\n", error->message);
      ecode = EXIT_FAILURE;
      g_clear_error (&error);
    }

  g_message ("Shutting down Nitronic Shell");
  _shell_global_notify_shutdown (shell_global_get ());
  g_object_unref (shell_global_get ());

  g_debug ("Tearing down the mutter context");
  meta_context_destroy (g_steal_pointer (&context));

  return ecode;
}
