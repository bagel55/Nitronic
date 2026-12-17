/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the shell's D-Bus activatable helpers share: options, the session
 * bus, owning their name, exporting one object, and following the shell so
 * they stop when it goes away. Replaces GNOME's js/dbusServices/dbusService.js.
 */

#pragma once

#include <gio/gio.h>

typedef struct _NitronicService NitronicService;

struct _NitronicService
{
  GMainLoop *loop;
  GDBusConnection *connection;
  guint object_id;
  /* the shell's unique name while it runs */
  char *shell_name;

  /* set before nitronic_service_run () */
  const char *object_path;
  const GDBusInterfaceVTable *vtable;
  /* (nullable) another name the object answers on, taken from whoever has it;
   * only the name given to nitronic_service_run () decides whether this
   * instance runs */
  const char *extra_name;
  /* called when the shell leaves the bus; NULL quits */
  void (*shell_vanished) (NitronicService *service);

  GDBusNodeInfo *node_info;
};

gboolean nitronic_service_init  (NitronicService *service,
                                 int             *argc,
                                 char          ***argv,
                                 GOptionGroup    *extra_options,
                                 const char      *introspection_xml,
                                 gboolean        *replace);

gboolean nitronic_service_run   (NitronicService *service,
                                 const char      *name,
                                 gboolean         replace);

void     nitronic_service_clear (NitronicService *service);
