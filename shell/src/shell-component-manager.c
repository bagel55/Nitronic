/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Enables the components the session mode lists (the keyring and polkit
 * agents, the network agent, automounting and autorun) and disables the ones
 * it stops listing. Components are created on first use, but not while the
 * session is locked.
 * Replaces js/ui/components.js.
 */

#include "config.h"

#include "shell-automount.h"
#include "shell-component-manager.h"
#include "shell-keyring-dialog.h"
#include "shell-polkit-agent.h"
#include "shell-session-mode.h"
#ifdef HAVE_NETWORKMANAGER
#include "shell-network.h"
#endif

typedef struct
{
  const char *name;
  gpointer (*create)  (void);
  void     (*enable)  (gpointer component);
  void     (*disable) (gpointer component);
} ComponentType;

#define COMPONENT(prefix) \
  static gpointer prefix##_create (void) { return prefix##_new (); } \
  static void prefix##_on (gpointer c) { prefix##_enable (c); } \
  static void prefix##_off (gpointer c) { prefix##_disable (c); }

COMPONENT (shell_keyring_prompter)
#ifdef HAVE_NETWORKMANAGER
COMPONENT (shell_network_agent_component)
#endif
COMPONENT (shell_polkit_agent)
COMPONENT (shell_automount_manager)
COMPONENT (shell_autorun_manager)

#define COMPONENT_TYPE(name, prefix) { name, prefix##_create, prefix##_on, prefix##_off }

static const ComponentType component_types[] = {
  COMPONENT_TYPE ("keyring", shell_keyring_prompter),
#ifdef HAVE_NETWORKMANAGER
  COMPONENT_TYPE ("networkAgent", shell_network_agent_component),
#endif
  COMPONENT_TYPE ("polkitAgent", shell_polkit_agent),
  COMPONENT_TYPE ("automountManager", shell_automount_manager),
  COMPONENT_TYPE ("autorunManager", shell_autorun_manager),
};

struct _ShellComponentManager
{
  GObject parent_instance;

  ShellSessionMode *session_mode;
  GHashTable *components;     /* name → component */
  GStrv enabled;
};

G_DEFINE_FINAL_TYPE (ShellComponentManager, shell_component_manager, G_TYPE_OBJECT)

static const ComponentType *
lookup_type (const char *name)
{
  for (gsize i = 0; i < G_N_ELEMENTS (component_types); i++)
    {
      if (g_str_equal (component_types[i].name, name))
        return &component_types[i];
    }
  return NULL;
}

static void
enable_component (ShellComponentManager *self,
                  const char            *name)
{
  const ComponentType *type = lookup_type (name);
  gpointer component;

  if (!type)
    {
      g_warning ("Components: unknown session component ‘%s’", name);
      return;
    }

  component = g_hash_table_lookup (self->components, name);
  if (!component)
    {
      if (shell_session_mode_get_is_locked (self->session_mode))
        return;

      component = type->create ();
      g_hash_table_insert (self->components, g_strdup (name), component);
    }

  type->enable (component);
}

static void
disable_component (ShellComponentManager *self,
                   const char            *name)
{
  const ComponentType *type = lookup_type (name);
  gpointer component = g_hash_table_lookup (self->components, name);

  if (type && component)
    type->disable (component);
}

static void
on_session_mode_updated (ShellComponentManager *self)
{
  g_auto (GStrv) components = NULL;

  g_object_get (self->session_mode, "components", &components, NULL);
  if (!components)
    components = g_new0 (char *, 1);

  for (char **name = components; *name; name++)
    {
      if (!self->enabled || !g_strv_contains ((const char * const *) self->enabled, *name))
        enable_component (self, *name);
    }

  for (char **name = self->enabled; name && *name; name++)
    {
      if (!g_strv_contains ((const char * const *) components, *name))
        disable_component (self, *name);
    }

  g_strfreev (self->enabled);
  self->enabled = g_steal_pointer (&components);
}

static void
shell_component_manager_dispose (GObject *object)
{
  ShellComponentManager *self = SHELL_COMPONENT_MANAGER (object);

  if (self->session_mode)
    g_signal_handlers_disconnect_by_data (self->session_mode, self);
  g_clear_object (&self->session_mode);

  /* components must stop serving (the keyring prompter unregisters from the
   * bus) before they're freed */
  for (char **name = self->enabled; self->components && name && *name; name++)
    disable_component (self, *name);

  g_clear_pointer (&self->components, g_hash_table_unref);
  g_clear_pointer (&self->enabled, g_strfreev);

  G_OBJECT_CLASS (shell_component_manager_parent_class)->dispose (object);
}

static void
shell_component_manager_class_init (ShellComponentManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_component_manager_dispose;
}

static void
shell_component_manager_init (ShellComponentManager *self)
{
  self->components = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
}

/**
 * shell_component_manager_new:
 *
 * Returns: (transfer full): a new #ShellComponentManager
 */
ShellComponentManager *
shell_component_manager_new (void)
{
  ShellComponentManager *self = g_object_new (SHELL_TYPE_COMPONENT_MANAGER, NULL);

  self->session_mode = g_object_ref (shell_session_mode_get_default ());
  g_signal_connect_swapped (self->session_mode, "updated",
                            G_CALLBACK (on_session_mode_updated), self);
  on_session_mode_updated (self);

  return self;
}
