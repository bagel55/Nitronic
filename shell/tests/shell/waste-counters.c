/* SPDX-License-Identifier: GPL-2.0-or-later */
/* LD_PRELOADed into the shell by the waste check (nix/tests/waste.nix), it
 * counts inside a window the waste modules open and close: main-loop
 * dispatches by source name and thread, GObjects created by type,
 * allocations on the main thread, clutter_actor_allocate, _paint (actors
 * visited) and _continue_paint (actors drawn past culling, and effects) calls,
 * StWidget::style-changed emissions (widgets restyled),
 * synchronous D-Bus calls by interface and method, and each thread's
 * context switches. Counts only, never times: they don't depend on the
 * renderer, so they hold under llvmpipe.
 *
 * Interposition sees calls that cross a library boundary. GLib and GIO bind
 * their own calls to themselves (-Bsymbolic-functions), so what they create
 * inside themselves is missed: objects libgobject makes for itself (GBinding),
 * sources GLib attaches inside libglib (g_main_context_invoke, child sources).
 * GLib's timeout, idle, child-watch and fd adds are reimplemented here with
 * GLib's own public calls so their sources are seen. The bpftrace report
 * (`nix run .#waste-report`) sees everything, as root outside the sandbox. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "waste-counters.h"

#define EXPORT __attribute__ ((visibility ("default")))
#define TLS __thread __attribute__ ((tls_model ("initial-exec")))

extern void *__libc_malloc (size_t size);
extern void *__libc_calloc (size_t n, size_t size);

static gboolean active;
static int counting;
static pid_t main_pid;

static TLS int tls_is_main = -1;
static TLS int tls_in_hook;
static TLS char tls_thread[16];

static GMutex lock;
static GHashTable *dispatches;   /* "thread\tname" -> count */
static GHashTable *objects;      /* GType -> count */
static GHashTable *dbus_sync;    /* "interface.method" -> count */
static GHashTable *extras;       /* key -> gint64 */
static GHashTable *switches0;    /* tid -> "comm\tcount" at the window's start */
static gint64 mallocs_main, allocate_calls, paint_calls, draw_calls, styles_changed;

#define REAL(ret, name, args) \
  static ret (*real_##name) args; \
  if (!real_##name) real_##name = (ret (*) args) dlsym (RTLD_NEXT, #name)

static inline gboolean
is_main (void)
{
  if (tls_is_main < 0)
    tls_is_main = syscall (SYS_gettid) == getpid ();
  return tls_is_main;
}

static inline gboolean
on (void)
{
  return __atomic_load_n (&counting, __ATOMIC_RELAXED) && !tls_in_hook;
}

static void
bump (GHashTable *table, gpointer key, gboolean dup_key)
{
  gpointer old;

  tls_in_hook++;
  g_mutex_lock (&lock);
  old = g_hash_table_lookup (table, key);
  if (old)
    g_hash_table_insert (table, dup_key ? g_strdup (key) : key, GSIZE_TO_POINTER (GPOINTER_TO_SIZE (old) + 1));
  else
    g_hash_table_insert (table, dup_key ? g_strdup (key) : key, GSIZE_TO_POINTER (1));
  g_mutex_unlock (&lock);
  tls_in_hook--;
}

/* Allocations */

EXPORT void *
malloc (size_t size)
{
  if (on () && is_main ())
    __atomic_add_fetch (&mallocs_main, 1, __ATOMIC_RELAXED);
  return __libc_malloc (size);
}

EXPORT void *
calloc (size_t n, size_t size)
{
  if (on () && is_main ())
    __atomic_add_fetch (&mallocs_main, 1, __ATOMIC_RELAXED);
  return __libc_calloc (n, size);
}

/* Objects */

static void
count_object (GType type)
{
  if (on ())
    bump (objects, (gpointer) type, FALSE);
}

EXPORT gpointer
g_object_new (GType type, const char *first_property_name, ...)
{
  va_list ap;
  gpointer object;
  REAL (GObject *, g_object_new_valist, (GType, const char *, va_list));

  count_object (type);
  va_start (ap, first_property_name);
  object = real_g_object_new_valist (type, first_property_name, ap);
  va_end (ap);
  return object;
}

EXPORT GObject *
g_object_new_valist (GType type, const char *first_property_name, va_list ap)
{
  REAL (GObject *, g_object_new_valist, (GType, const char *, va_list));

  count_object (type);
  return real_g_object_new_valist (type, first_property_name, ap);
}

EXPORT GObject *
g_object_new_with_properties (GType type, guint n, const char *names[], const GValue values[])
{
  REAL (GObject *, g_object_new_with_properties, (GType, guint, const char **, const GValue *));

  count_object (type);
  return real_g_object_new_with_properties (type, n, names, values);
}

G_GNUC_BEGIN_IGNORE_DEPRECATIONS
EXPORT gpointer
g_object_newv (GType type, guint n, GParameter *parameters)
{
  REAL (gpointer, g_object_newv, (GType, guint, GParameter *));

  count_object (type);
  return real_g_object_newv (type, n, parameters);
}
G_GNUC_END_IGNORE_DEPRECATIONS

/* Actors */

EXPORT void
clutter_actor_allocate (gpointer self, gconstpointer box)
{
  REAL (void, clutter_actor_allocate, (gpointer, gconstpointer));

  if (on () && is_main ())
    __atomic_add_fetch (&allocate_calls, 1, __ATOMIC_RELAXED);
  real_clutter_actor_allocate (self, box);
}

EXPORT void
clutter_actor_paint (gpointer self, gpointer paint_context)
{
  REAL (void, clutter_actor_paint, (gpointer, gpointer));

  if (on () && is_main ())
    __atomic_add_fetch (&paint_calls, 1, __ATOMIC_RELAXED);
  real_clutter_actor_paint (self, paint_context);
}

/* Past culling: an actor that draws, once more per effect it runs */
EXPORT void
clutter_actor_continue_paint (gpointer self, gpointer paint_context)
{
  REAL (void, clutter_actor_continue_paint, (gpointer, gpointer));

  if (on () && is_main ())
    __atomic_add_fetch (&draw_calls, 1, __ATOMIC_RELAXED);
  real_clutter_actor_continue_paint (self, paint_context);
}

/* Synchronous D-Bus */

static void
count_sync (const char *interface, const char *method)
{
  g_autofree char *key = NULL;

  if (!on ())
    return;
  tls_in_hook++;
  key = g_strdup_printf ("%s.%s", interface ? interface : "?", method ? method : "?");
  tls_in_hook--;
  bump (dbus_sync, key, TRUE);
}

EXPORT GVariant *
g_dbus_connection_call_sync (GDBusConnection *connection, const char *bus_name, const char *object_path,
                             const char *interface_name, const char *method_name, GVariant *parameters,
                             const GVariantType *reply_type, GDBusCallFlags flags, int timeout_msec,
                             GCancellable *cancellable, GError **error)
{
  REAL (GVariant *, g_dbus_connection_call_sync,
        (GDBusConnection *, const char *, const char *, const char *, const char *, GVariant *,
         const GVariantType *, GDBusCallFlags, int, GCancellable *, GError **));

  count_sync (interface_name, method_name);
  return real_g_dbus_connection_call_sync (connection, bus_name, object_path, interface_name, method_name,
                                           parameters, reply_type, flags, timeout_msec, cancellable, error);
}

EXPORT GVariant *
g_dbus_connection_call_with_unix_fd_list_sync (GDBusConnection *connection, const char *bus_name,
                                               const char *object_path, const char *interface_name,
                                               const char *method_name, GVariant *parameters,
                                               const GVariantType *reply_type, GDBusCallFlags flags,
                                               int timeout_msec, GUnixFDList *fd_list,
                                               GUnixFDList **out_fd_list, GCancellable *cancellable,
                                               GError **error)
{
  REAL (GVariant *, g_dbus_connection_call_with_unix_fd_list_sync,
        (GDBusConnection *, const char *, const char *, const char *, const char *, GVariant *,
         const GVariantType *, GDBusCallFlags, int, GUnixFDList *, GUnixFDList **, GCancellable *, GError **));

  count_sync (interface_name, method_name);
  return real_g_dbus_connection_call_with_unix_fd_list_sync (connection, bus_name, object_path, interface_name,
                                                             method_name, parameters, reply_type, flags,
                                                             timeout_msec, fd_list, out_fd_list, cancellable,
                                                             error);
}

EXPORT GDBusMessage *
g_dbus_connection_send_message_with_reply_sync (GDBusConnection *connection, GDBusMessage *message,
                                                GDBusSendMessageFlags flags, int timeout_msec,
                                                volatile guint32 *out_serial, GCancellable *cancellable,
                                                GError **error)
{
  REAL (GDBusMessage *, g_dbus_connection_send_message_with_reply_sync,
        (GDBusConnection *, GDBusMessage *, GDBusSendMessageFlags, int, volatile guint32 *, GCancellable *,
         GError **));

  count_sync (g_dbus_message_get_interface (message), g_dbus_message_get_member (message));
  return real_g_dbus_connection_send_message_with_reply_sync (connection, message, flags, timeout_msec,
                                                              out_serial, cancellable, error);
}

EXPORT GVariant *
g_dbus_proxy_call_sync (GDBusProxy *proxy, const char *method_name, GVariant *parameters,
                        GDBusCallFlags flags, int timeout_msec, GCancellable *cancellable, GError **error)
{
  REAL (GVariant *, g_dbus_proxy_call_sync,
        (GDBusProxy *, const char *, GVariant *, GDBusCallFlags, int, GCancellable *, GError **));

  count_sync (g_dbus_proxy_get_interface_name (proxy), method_name);
  return real_g_dbus_proxy_call_sync (proxy, method_name, parameters, flags, timeout_msec, cancellable, error);
}

EXPORT GVariant *
g_dbus_proxy_call_with_unix_fd_list_sync (GDBusProxy *proxy, const char *method_name, GVariant *parameters,
                                          GDBusCallFlags flags, int timeout_msec, GUnixFDList *fd_list,
                                          GUnixFDList **out_fd_list, GCancellable *cancellable, GError **error)
{
  REAL (GVariant *, g_dbus_proxy_call_with_unix_fd_list_sync,
        (GDBusProxy *, const char *, GVariant *, GDBusCallFlags, int, GUnixFDList *, GUnixFDList **,
         GCancellable *, GError **));

  count_sync (g_dbus_proxy_get_interface_name (proxy), method_name);
  return real_g_dbus_proxy_call_with_unix_fd_list_sync (proxy, method_name, parameters, flags, timeout_msec,
                                                        fd_list, out_fd_list, cancellable, error);
}

/* A proxy made synchronously blocks on its properties (GetAll) unless told not to */
EXPORT GDBusProxy *
g_dbus_proxy_new_sync (GDBusConnection *connection, GDBusProxyFlags flags, GDBusInterfaceInfo *info,
                       const char *name, const char *object_path, const char *interface_name,
                       GCancellable *cancellable, GError **error)
{
  REAL (GDBusProxy *, g_dbus_proxy_new_sync,
        (GDBusConnection *, GDBusProxyFlags, GDBusInterfaceInfo *, const char *, const char *, const char *,
         GCancellable *, GError **));

  count_sync (interface_name, "<new proxy>");
  return real_g_dbus_proxy_new_sync (connection, flags, info, name, object_path, interface_name, cancellable,
                                     error);
}

EXPORT GDBusProxy *
g_dbus_proxy_new_for_bus_sync (GBusType bus_type, GDBusProxyFlags flags, GDBusInterfaceInfo *info,
                               const char *name, const char *object_path, const char *interface_name,
                               GCancellable *cancellable, GError **error)
{
  REAL (GDBusProxy *, g_dbus_proxy_new_for_bus_sync,
        (GBusType, GDBusProxyFlags, GDBusInterfaceInfo *, const char *, const char *, const char *,
         GCancellable *, GError **));

  count_sync (interface_name, "<new proxy>");
  return real_g_dbus_proxy_new_for_bus_sync (bus_type, flags, info, name, object_path, interface_name,
                                             cancellable, error);
}

/* gdbus-codegen's _new_sync and _new_for_bus_sync */
EXPORT gpointer
g_initable_new (GType type, GCancellable *cancellable, GError **error, const char *first_property_name, ...)
{
  va_list ap;
  gpointer object;
  REAL (GObject *, g_initable_new_valist, (GType, const char *, va_list, GCancellable *, GError **));

  if (g_type_is_a (type, G_TYPE_DBUS_PROXY))
    count_sync (g_type_name (type), "<new proxy>");
  va_start (ap, first_property_name);
  object = real_g_initable_new_valist (type, first_property_name, ap, cancellable, error);
  va_end (ap);
  return object;
}

/* Main-loop dispatches. Each source's functions are swapped at attach for a
 * copy whose dispatch counts, keyed by the source's name when it dispatches. */

typedef struct
{
  GSourceFuncs funcs; /* first: the source's source_funcs points here */
  const GSourceFuncs *orig;
} WrapFuncs;

static GHashTable *wraps; /* orig -> WrapFuncs, never freed: one per kind of source */

static const char *
thread_name (void)
{
  if (!tls_thread[0])
    {
      if (is_main ())
        strcpy (tls_thread, "main");
      else if (prctl (PR_GET_NAME, tls_thread) != 0 || !tls_thread[0])
        strcpy (tls_thread, "?");
    }
  return tls_thread;
}

static gboolean
wrap_dispatch (GSource *source, GSourceFunc callback, gpointer user_data)
{
  const WrapFuncs *wrap = (const WrapFuncs *) source->source_funcs;

  if (on ())
    {
      const char *name = g_source_get_name (source);
      char key[256];

      if (!name)
        {
          Dl_info info;

          tls_in_hook++;
          if (dladdr ((void *) wrap->orig->dispatch, &info) && info.dli_fname)
            {
              const char *base = strrchr (info.dli_fname, '/');
              g_snprintf (key, sizeof key, "%s\t(unnamed: %s)", thread_name (), base ? base + 1 : info.dli_fname);
            }
          else
            g_snprintf (key, sizeof key, "%s\t(unnamed)", thread_name ());
          tls_in_hook--;
        }
      else
        g_snprintf (key, sizeof key, "%s\t%s", thread_name (), name);
      bump (dispatches, key, TRUE);
    }
  return wrap->orig->dispatch (source, callback, user_data);
}

static void
wrap_source (GSource *source)
{
  WrapFuncs *wrap;

  if (!active || !source->source_funcs->dispatch || source->source_funcs->dispatch == wrap_dispatch)
    return;
  tls_in_hook++;
  g_mutex_lock (&lock);
  wrap = g_hash_table_lookup (wraps, source->source_funcs);
  if (!wrap)
    {
      wrap = g_new0 (WrapFuncs, 1);
      wrap->funcs = *source->source_funcs;
      wrap->funcs.dispatch = wrap_dispatch;
      wrap->orig = source->source_funcs;
      g_hash_table_insert (wraps, (gpointer) source->source_funcs, wrap);
    }
  g_mutex_unlock (&lock);
  tls_in_hook--;
  source->source_funcs = &wrap->funcs;
}

EXPORT guint
g_source_attach (GSource *source, GMainContext *context)
{
  REAL (guint, g_source_attach, (GSource *, GMainContext *));

  wrap_source (source);
  return real_g_source_attach (source, context);
}

static guint
attach_with (GSource *source, int priority, int default_priority, GSourceFunc function, gpointer data,
             GDestroyNotify notify)
{
  guint id;

  if (priority != default_priority)
    g_source_set_priority (source, priority);
  g_source_set_callback (source, function, data, notify);
  id = g_source_attach (source, NULL);
  g_source_unref (source);
  return id;
}

typedef struct
{
  GSourceOnceFunc function;
  gpointer data;
} Once;

static gboolean
once_dispatch (gpointer data)
{
  Once *once = data;

  once->function (once->data);
  return G_SOURCE_REMOVE;
}

static guint
attach_once (GSource *source, GSourceOnceFunc function, gpointer data)
{
  Once *once = g_new (Once, 1);

  once->function = function;
  once->data = data;
  g_source_set_callback (source, once_dispatch, once, g_free);
  {
    guint id = g_source_attach (source, NULL);
    g_source_unref (source);
    return id;
  }
}

EXPORT guint
g_timeout_add_full (int priority, guint interval, GSourceFunc function, gpointer data, GDestroyNotify notify)
{
  return attach_with (g_timeout_source_new (interval), priority, G_PRIORITY_DEFAULT, function, data, notify);
}

EXPORT guint
g_timeout_add (guint interval, GSourceFunc function, gpointer data)
{
  return g_timeout_add_full (G_PRIORITY_DEFAULT, interval, function, data, NULL);
}

EXPORT guint
g_timeout_add_once (guint interval, GSourceOnceFunc function, gpointer data)
{
  return attach_once (g_timeout_source_new (interval), function, data);
}

EXPORT guint
g_timeout_add_seconds_full (int priority, guint interval, GSourceFunc function, gpointer data,
                            GDestroyNotify notify)
{
  return attach_with (g_timeout_source_new_seconds (interval), priority, G_PRIORITY_DEFAULT, function, data,
                      notify);
}

EXPORT guint
g_timeout_add_seconds (guint interval, GSourceFunc function, gpointer data)
{
  return g_timeout_add_seconds_full (G_PRIORITY_DEFAULT, interval, function, data, NULL);
}

EXPORT guint
g_timeout_add_seconds_once (guint interval, GSourceOnceFunc function, gpointer data)
{
  return attach_once (g_timeout_source_new_seconds (interval), function, data);
}

EXPORT guint
g_idle_add_full (int priority, GSourceFunc function, gpointer data, GDestroyNotify notify)
{
  return attach_with (g_idle_source_new (), priority, G_PRIORITY_DEFAULT_IDLE, function, data, notify);
}

EXPORT guint
g_idle_add (GSourceFunc function, gpointer data)
{
  return g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, function, data, NULL);
}

EXPORT guint
g_idle_add_once (GSourceOnceFunc function, gpointer data)
{
  return attach_once (g_idle_source_new (), function, data);
}

EXPORT guint
g_child_watch_add_full (int priority, GPid pid, GChildWatchFunc function, gpointer data, GDestroyNotify notify)
{
  return attach_with (g_child_watch_source_new (pid), priority, G_PRIORITY_DEFAULT, (GSourceFunc) function,
                      data, notify);
}

EXPORT guint
g_child_watch_add (GPid pid, GChildWatchFunc function, gpointer data)
{
  return g_child_watch_add_full (G_PRIORITY_DEFAULT, pid, function, data, NULL);
}

EXPORT guint
g_unix_fd_add_full (int priority, int fd, GIOCondition condition, GUnixFDSourceFunc function, gpointer data,
                    GDestroyNotify notify)
{
  return attach_with (g_unix_fd_source_new (fd, condition), priority, G_PRIORITY_DEFAULT,
                      (GSourceFunc) function, data, notify);
}

EXPORT guint
g_unix_fd_add (int fd, GIOCondition condition, GUnixFDSourceFunc function, gpointer data)
{
  return g_unix_fd_add_full (G_PRIORITY_DEFAULT, fd, condition, function, data, NULL);
}

/* Context switches per thread, from /proc */

static gboolean
read_switches (const char *tid, char comm[16], gint64 *switches)
{
  g_autofree char *path = g_strdup_printf ("/proc/self/task/%s/status", tid);
  g_autofree char *status = NULL;
  g_auto (GStrv) lines = NULL;

  if (!g_file_get_contents (path, &status, NULL, NULL))
    return FALSE;
  *switches = 0;
  comm[0] = 0;
  lines = g_strsplit (status, "\n", -1);
  for (char **l = lines; *l; l++)
    {
      if (g_str_has_prefix (*l, "Name:\t"))
        g_strlcpy (comm, *l + 6, 16);
      else if (g_str_has_prefix (*l, "voluntary_ctxt_switches:") ||
               g_str_has_prefix (*l, "nonvoluntary_ctxt_switches:"))
        *switches += g_ascii_strtoll (strchr (*l, ':') + 1, NULL, 10);
    }
  return TRUE;
}

/* tid -> "comm\tswitches" */
static GHashTable *
snapshot_switches (void)
{
  GHashTable *snap = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  GDir *dir = g_dir_open ("/proc/self/task", 0, NULL);
  const char *tid;

  while (dir && (tid = g_dir_read_name (dir)))
    {
      char comm[16];
      gint64 n;

      if (read_switches (tid, comm, &n))
        g_hash_table_insert (snap, g_strdup (tid), g_strdup_printf ("%s\t%" G_GINT64_FORMAT, comm, n));
    }
  if (dir)
    g_dir_close (dir);
  return snap;
}

/* The window */

static void
emit_marker (const char *name)
{
  g_autofree char *path = g_strdup_printf ("/waste-mark/%s", name);
  GBusType buses[] = { G_BUS_TYPE_SESSION, G_BUS_TYPE_SYSTEM };
  gboolean begin = g_str_has_suffix (name, "-begin");

  /* An open that fails, for the strace logs: a window's begin is marked
   * after the bus signals below, so the gdbus and pool threads' work
   * sending them stays outside it, and its end before them */
  if (!begin)
    syscall (SYS_openat, AT_FDCWD, path, O_RDONLY);
  /* A signal on each bus, for the bus monitor; flushed so it doesn't land in the window */
  for (guint i = 0; i < G_N_ELEMENTS (buses); i++)
    {
      g_autoptr (GDBusConnection) bus = g_bus_get_sync (buses[i], NULL, NULL);

      if (!bus)
        continue;
      g_dbus_connection_emit_signal (bus, NULL, "/org/nitronic/Waste", "org.nitronic.Waste", "Mark",
                                     g_variant_new ("(s)", name), NULL);
      g_dbus_connection_flush_sync (bus, NULL, NULL);
    }
  if (begin)
    syscall (SYS_openat, AT_FDCWD, path, O_RDONLY);
}

EXPORT void
waste_mark (const char *name)
{
  if (!active)
    return;
  emit_marker (name);
}

static void
reset (void)
{
  g_hash_table_remove_all (dispatches);
  g_hash_table_remove_all (objects);
  g_hash_table_remove_all (dbus_sync);
  g_hash_table_remove_all (extras);
  mallocs_main = allocate_calls = paint_calls = draw_calls = styles_changed = 0;
}

/* StWidget::style-changed, every widget's restyle (St emits it once per new
 * theme node a widget takes; a restyle that finds the same node emits none) */
static gboolean
count_style_changed (GSignalInvocationHint *hint, guint n_params, const GValue *params, gpointer data)
{
  if (counting && is_main ())
    styles_changed++;
  return TRUE;
}

static void
hook_style_changed (void)
{
  static gboolean hooked;
  GType type;
  guint id;

  if (hooked || !(type = g_type_from_name ("StWidget")))
    return;
  id = g_signal_lookup ("style-changed", type);
  if (id == 0)
    return;
  g_signal_add_emission_hook (id, 0, count_style_changed, NULL, NULL);
  hooked = TRUE;
}

EXPORT void
waste_begin (const char *name)
{
  g_autofree char *mark = g_strdup_printf ("%s-begin", name);

  if (!active)
    return;
  emit_marker (mark);
  hook_style_changed ();
  g_mutex_lock (&lock);
  reset ();
  g_mutex_unlock (&lock);
  g_clear_pointer (&switches0, g_hash_table_unref);
  switches0 = snapshot_switches ();
  __atomic_store_n (&counting, 1, __ATOMIC_SEQ_CST);
}

EXPORT void
waste_set (const char *key, gint64 value)
{
  if (!active)
    return;
  tls_in_hook++;
  g_hash_table_insert (extras, g_strdup (key), g_memdup2 (&value, sizeof value));
  tls_in_hook--;
}

EXPORT gint64
waste_count_libraries (void)
{
  g_autofree char *maps = NULL;
  g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_auto (GStrv) lines = NULL;

  gint64 n;

  tls_in_hook++;
  if (g_file_get_contents ("/proc/self/maps", &maps, NULL, NULL))
    {
      lines = g_strsplit (maps, "\n", -1);
      for (char **l = lines; *l; l++)
        {
          const char *path = strchr (*l, '/');

          if (path && strstr (path, ".so"))
            g_hash_table_add (seen, g_strdup (path));
        }
    }
  n = g_hash_table_size (seen);
  tls_in_hook--;
  return n;
}

static void
json_string (GString *out, const char *s)
{
  g_string_append_c (out, '"');
  for (const unsigned char *p = (const unsigned char *) s; *p; p++)
    {
      if (*p == '"' || *p == '\\')
        g_string_append_printf (out, "\\%c", *p);
      else if (*p < 0x20)
        g_string_append_printf (out, "\\u%04x", *p);
      else
        g_string_append_c (out, *p);
    }
  g_string_append_c (out, '"');
}

static void
json_map (GString *out, const char *name, GHashTable *map, gboolean gtype_keys)
{
  GHashTableIter iter;
  gpointer key, value;
  gboolean first = TRUE;

  g_string_append_printf (out, ",\n  \"%s\": {", name);
  g_hash_table_iter_init (&iter, map);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      g_string_append (out, first ? "\n    " : ",\n    ");
      first = FALSE;
      json_string (out, gtype_keys ? g_type_name ((GType) key) : key);
      g_string_append_printf (out, ": %" G_GSIZE_FORMAT, GPOINTER_TO_SIZE (value));
    }
  g_string_append (out, "}");
}

EXPORT void
waste_end (const char *name)
{
  g_autoptr (GHashTable) switches1 = NULL;
  g_autoptr (GHashTable) wakeups = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr (GString) out = g_string_new ("{");
  g_autofree char *mark = g_strdup_printf ("%s-end", name);
  g_autofree char *path = NULL;
  GHashTableIter iter;
  gpointer key, value;

  if (!active)
    {
      g_printerr ("waste: the counters aren't loaded (LD_PRELOAD)\n");
      return;
    }
  __atomic_store_n (&counting, 0, __ATOMIC_SEQ_CST);
  switches1 = snapshot_switches ();
  emit_marker (mark);

  /* Context switches by thread name: a thread that started in the window counts whole */
  g_hash_table_iter_init (&iter, switches1);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      const char *before = switches0 ? g_hash_table_lookup (switches0, key) : NULL;
      const char *tab = strchr (value, '\t');
      g_autofree char *comm = g_strndup (value, tab - (const char *) value);
      gint64 n = g_ascii_strtoll (tab + 1, NULL, 10);

      if (before)
        n -= g_ascii_strtoll (strchr (before, '\t') + 1, NULL, 10);
      n += GPOINTER_TO_SIZE (g_hash_table_lookup (wakeups, comm));
      g_hash_table_insert (wakeups, g_steal_pointer (&comm), GSIZE_TO_POINTER (n));
    }

  g_string_append_printf (out, "\n  \"mallocs_main\": %" G_GINT64_FORMAT, mallocs_main);
  g_string_append_printf (out, ",\n  \"allocate_calls\": %" G_GINT64_FORMAT, allocate_calls);
  g_string_append_printf (out, ",\n  \"paint_calls\": %" G_GINT64_FORMAT, paint_calls);
  g_string_append_printf (out, ",\n  \"draw_calls\": %" G_GINT64_FORMAT, draw_calls);
  g_string_append_printf (out, ",\n  \"styles_changed\": %" G_GINT64_FORMAT, styles_changed);
  g_hash_table_iter_init (&iter, extras);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      g_string_append (out, ",\n  ");
      json_string (out, key);
      g_string_append_printf (out, ": %" G_GINT64_FORMAT, *(gint64 *) value);
    }
  json_map (out, "dispatches", dispatches, FALSE);
  json_map (out, "objects", objects, TRUE);
  json_map (out, "dbus_sync", dbus_sync, FALSE);
  json_map (out, "context_switches", wakeups, FALSE);
  g_string_append (out, "\n}\n");

  path = g_strdup_printf ("%s/%s.json", g_getenv ("WASTE_OUT") ? g_getenv ("WASTE_OUT") : ".", name);
  if (!g_file_set_contents (path, out->str, out->len, NULL))
    g_printerr ("waste: can't write %s\n", path);
}

/* Where the startup window opens, for the report's bpftrace to hook */
EXPORT __attribute__ ((noinline)) void
waste_startup_begin (void)
{
  __asm__ volatile ("");
}

__attribute__ ((constructor)) static void
waste_init (void)
{
  char exe[4096];
  ssize_t len = readlink ("/proc/self/exe", exe, sizeof exe - 1);
  const char *base;

  /* The shell itself, not the wrapper that execs it (argv[0] stays the
   * wrapper's name, so the executable decides); and not its children */
  if (len <= 0)
    return;
  exe[len] = 0;
  base = strrchr (exe, '/');
  if (strcmp (base ? base + 1 : exe, ".nitronic-shell-wrapped") != 0)
    return;
  unsetenv ("LD_PRELOAD");
  main_pid = getpid ();
  dispatches = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  objects = g_hash_table_new (NULL, NULL);
  dbus_sync = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  extras = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  wraps = g_hash_table_new (NULL, NULL);
  active = TRUE;
  /* The startup window opens here, before the shell runs a line */
  if (g_getenv ("WASTE_FROM_START"))
    {
      waste_startup_begin ();
      switches0 = snapshot_switches ();
      counting = 1;
    }
}
