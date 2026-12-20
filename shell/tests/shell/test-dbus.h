/* SPDX-License-Identifier: GPL-2.0-or-later */
/* D-Bus calls from a test module as another process makes them: on a private
 * connection of its own, waited for while the shell's main loop runs. */
#pragma once

#include <gio/gio.h>

#include "test-util.h"

#define TEST_DBUS_TIMEOUT_MS 20000

typedef struct
{
  gboolean done;
  GVariant *reply;
  GError *error;
} TestDBusCall;

static inline void
test_dbus_on_reply (GObject *source, GAsyncResult *result, gpointer user_data)
{
  TestDBusCall *call = user_data;

  call->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &call->error);
  call->done = TRUE;
}

static inline gboolean
test_dbus_call_done (gpointer user_data)
{
  return ((TestDBusCall *) user_data)->done;
}

/* Starts a call; finish it with test_dbus_finish (). For methods that wait on
 * the user (a picker the test then cancels by key). */
static inline TestDBusCall *
test_dbus_begin (GDBusConnection *bus, const char *name, const char *path, const char *iface,
                 const char *method, GVariant *params)
{
  TestDBusCall *call = g_new0 (TestDBusCall, 1);

  g_dbus_connection_call (bus, name, path, iface, method, params, NULL,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, TEST_DBUS_TIMEOUT_MS, NULL,
                          test_dbus_on_reply, call);
  return call;
}

/* Waits for @call and frees it: its reply, or NULL with @error set (the
 * remote error stripped to its message). */
static inline GVariant *
test_dbus_finish (TestDBusCall *call, const char *method, GError **error)
{
  GVariant *reply;

  if (!shell_automation_wait_for (test_dbus_call_done, call, TEST_DBUS_TIMEOUT_MS + 5000))
    {
      /* The reply still lands on @call later: leak it rather than free it under the callback */
      g_set_error (error, TEST_ERROR, 0, "%s got no reply", method);
      return NULL;
    }
  reply = call->reply;
  if (call->error)
    {
      g_dbus_error_strip_remote_error (call->error);
      g_propagate_error (error, call->error);
    }
  g_free (call);
  return reply;
}

static inline GVariant *
test_dbus_call (GDBusConnection *bus, const char *name, const char *path, const char *iface,
                const char *method, GVariant *params, GError **error)
{
  return test_dbus_finish (test_dbus_begin (bus, name, path, iface, method, params), method, error);
}

/* Fails unless the call is refused with @code (a GDBusError). */
static inline gboolean
test_dbus_expect_error (GDBusConnection *bus, const char *name, const char *path, const char *iface,
                        const char *method, GVariant *params, int code, GError **error)
{
  g_autoptr (GError) call_error = NULL;
  g_autoptr (GVariant) reply = test_dbus_call (bus, name, path, iface, method, params, &call_error);

  if (reply)
    return test_fail (error, "%s succeeded where it should be refused", method);
  if (!g_error_matches (call_error, G_DBUS_ERROR, code))
    return test_fail (error, "%s failed with \"%s\", not the expected error", method, call_error->message);
  return TRUE;
}

/* A connection of its own to the session bus, as another process has */
static inline GDBusConnection *
test_dbus_connect (GError **error)
{
  g_autofree char *address = g_dbus_address_get_for_bus_sync (G_BUS_TYPE_SESSION, NULL, error);
  GDBusConnection *bus;

  if (!address)
    return NULL;
  bus = g_dbus_connection_new_for_address_sync (address,
                                                G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                NULL, NULL, error);
  if (bus)
    g_dbus_connection_set_exit_on_close (bus, FALSE);
  return bus;
}

static inline gboolean
test_dbus_has_owner (GDBusConnection *bus, const char *name)
{
  g_autoptr (GVariant) reply =
    g_dbus_connection_call_sync (bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                 "org.freedesktop.DBus", "NameHasOwner", g_variant_new ("(s)", name),
                                 G_VARIANT_TYPE ("(b)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL);
  gboolean owned = FALSE;

  if (reply)
    g_variant_get (reply, "(b)", &owned);
  return owned;
}

typedef struct
{
  GDBusConnection *bus;
  const char *name;
  gboolean owned;
} TestDBusOwner;

static inline gboolean
test_dbus_owner_is (gpointer user_data)
{
  TestDBusOwner *wait = user_data;

  return test_dbus_has_owner (wait->bus, wait->name) == wait->owned;
}

/* Waits until @name has an owner on the bus (@owned) or none */
static inline gboolean
test_dbus_wait_owner (GDBusConnection *bus, const char *name, gboolean owned, guint timeout_ms)
{
  TestDBusOwner wait = { bus, name, owned };

  return shell_automation_wait_for (test_dbus_owner_is, &wait, timeout_ms);
}

/* Owns @name on @bus (replacing its owner if it allows that), synchronously */
static inline gboolean
test_dbus_own_name (GDBusConnection *bus, const char *name, GError **error)
{
  g_autoptr (GVariant) reply =
    g_dbus_connection_call_sync (bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                 "org.freedesktop.DBus", "RequestName",
                                 g_variant_new ("(su)", name, 0x2 /* REPLACE_EXISTING */),
                                 G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, error);
  guint result = 0;

  if (!reply)
    return FALSE;
  g_variant_get (reply, "(u)", &result);
  if (result != 1 /* PRIMARY_OWNER */ && result != 4 /* ALREADY_OWNER */)
    return test_fail (error, "could not own %s (%u)", name, result);
  return TRUE;
}
