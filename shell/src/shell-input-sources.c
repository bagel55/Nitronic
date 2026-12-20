/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Keyboard layouts and input methods: the keymap the compositor uses, the
 * IBus daemon and its candidate popup, the list of input sources with
 * switching between them, and the indicator in the top bar.
 * Replaces js/misc/keyboardManager.js, js/misc/ibusManager.js,
 * js/ui/ibusCandidatePopup.js and js/ui/status/keyboard.js.
 */

#include "config.h"

#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <libgnome-desktop/gnome-languages.h>
#include <libgnome-desktop/gnome-xkb-info.h>

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>
#include <meta/display.h>
#include <meta/keybindings.h>
#include <meta/meta-backend.h>
#include <meta/meta-keymap-description.h>
#include <meta/window.h>

#include "shell-input-sources.h"
#include "shell-action-modes.h"
#include "shell-box-pointer.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-popup-menu.h"
#include "shell-session-mode.h"
#include "shell-switcher-popup.h"
#include "shell-app-system.h"
#include "shell-util.h"
#include "shell-window-manager.h"

#define DEFAULT_LOCALE  "en_US"
#define DEFAULT_LAYOUT  "us"
#define DEFAULT_VARIANT ""

/* The XKB protocol doesn't allow for more than 4 layouts in a keymap.
 * Wayland doesn't impose this limit but X clients must keep working. */
#define MAX_LAYOUTS_PER_GROUP 4

#define IBUS_SYSTEMD_SERVICE "org.freedesktop.IBus.session.GNOME.service"
#define TYPING_BOOSTER_ENGINE "typing-booster"
#define FALLBACK_ENGINE_ID "xkb:us::eng"

/* The longest we keep the keyboard frozen until an input source is active. */
#define MAX_INPUT_SOURCE_ACTIVATION_TIME 4000 /* ms */
#define PRELOAD_ENGINES_DELAY_TIME 30 /* s */

#define INPUT_SOURCES_SCHEMA "org.gnome.desktop.input-sources"
#define WM_KEYBINDINGS_SCHEMA "org.gnome.desktop.wm.keybindings"

static GnomeXkbInfo *
get_xkb_info (void)
{
  static GnomeXkbInfo *xkb_info = NULL;

  if (!xkb_info)
    xkb_info = gnome_xkb_info_new ();

  return xkb_info;
}

static ClutterKeymap *
default_keymap (void)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterBackend *clutter_backend = clutter_context_get_backend (clutter_actor_get_context (stage));

  return clutter_seat_get_keymap (clutter_backend_get_default_seat (clutter_backend));
}

static gboolean
log_unless_cancelled (const GError *error)
{
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return FALSE;

  g_warning ("Input sources: %s", error->message);
  return TRUE;
}

/* ---------------------------------------------------------------------- */
/* KeyboardManager: the keymap the compositor uses                        */

typedef struct _LayoutGroup LayoutGroup;

typedef struct
{
  char *id;
  char *layout;
  char *variant;
  char *display_name;
  char *short_name;
  LayoutGroup *group;
  guint group_index;
} LayoutInfo;

struct _LayoutGroup
{
  GPtrArray *layouts;   /* LayoutInfo, not owned */
};

typedef struct
{
  char *layouts;
  char *variants;
  char *options;
  char *model;
} CurrentKeymap;

#define SHELL_TYPE_KEYBOARD_MANAGER (keyboard_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputKeyboardManager, keyboard_manager, SHELL, KEYBOARD_MANAGER, GObject)

struct _ShellInputKeyboardManager
{
  GObject parent_instance;

  LayoutInfo *current;
  char *locale_layout;
  char *locale_variant;
  GHashTable *layout_infos;  /* id -> LayoutInfo */
  GPtrArray *groups;         /* LayoutGroup */
  CurrentKeymap *current_keymap;

  GStrv xkb_options;
  char *xkb_model;

  MetaKeymapDescription *keymap_description;
  MetaKeymapDescription *our_keymap_description;
};

G_DEFINE_FINAL_TYPE (ShellInputKeyboardManager, keyboard_manager, G_TYPE_OBJECT)

enum { KEYMAP_CHANGED, N_KEYBOARD_SIGNALS };
static guint keyboard_signals[N_KEYBOARD_SIGNALS];

static void
layout_info_free (LayoutInfo *info)
{
  g_free (info->id);
  g_free (info->layout);
  g_free (info->variant);
  g_free (info->display_name);
  g_free (info->short_name);
  g_free (info);
}

static void
layout_group_free (LayoutGroup *group)
{
  g_ptr_array_unref (group->layouts);
  g_free (group);
}

static void
current_keymap_free (CurrentKeymap *keymap)
{
  if (!keymap)
    return;

  g_free (keymap->layouts);
  g_free (keymap->variants);
  g_free (keymap->options);
  g_free (keymap->model);
  g_free (keymap);
}

static gboolean
keyboard_manager_is_locale_layout (ShellInputKeyboardManager *self,
                                   const char                *layout,
                                   const char                *variant)
{
  return g_strcmp0 (layout, self->locale_layout) == 0 &&
         g_strcmp0 (variant, self->locale_variant) == 0;
}

static void
keyboard_manager_init_locale_layout (ShellInputKeyboardManager *self)
{
  const char * const *languages = g_get_language_names ();
  const char *locale = languages[0];
  const char *type, *id;
  const char *layout = NULL, *variant = NULL;

  if (!strchr (locale, '_'))
    locale = DEFAULT_LOCALE;

  if (!gnome_get_input_source_from_locale (locale, &type, &id))
    gnome_get_input_source_from_locale (DEFAULT_LOCALE, &type, &id);

  if (gnome_xkb_info_get_layout_info (get_xkb_info (), id, NULL, NULL, &layout, &variant))
    {
      self->locale_layout = g_strdup (layout);
      self->locale_variant = g_strdup (variant ? variant : "");
    }
  else
    {
      self->locale_layout = g_strdup (DEFAULT_LAYOUT);
      self->locale_variant = g_strdup (DEFAULT_VARIANT);
    }
}

static gboolean
keyboard_manager_is_external (ShellInputKeyboardManager *self)
{
  if (!self->keymap_description)
    return FALSE;
  if (!self->our_keymap_description)
    return TRUE;
  return !meta_keymap_description_direct_equal (self->keymap_description,
                                                self->our_keymap_description);
}

static gboolean
keyboard_manager_is_locked (ShellInputKeyboardManager *self)
{
  return self->keymap_description &&
         meta_keymap_description_is_locked (self->keymap_description);
}

/* Builds the comma-separated layout and variant strings for a group,
 * adding the locale's layout if the group lacks it. */
static void
build_group_strings (ShellInputKeyboardManager *self,
                     LayoutGroup               *group,
                     char                      **layouts,
                     char                      **variants,
                     GStrv                     *display_names,
                     GStrv                     *short_names)
{
  g_autoptr (GStrvBuilder) layout_builder = g_strv_builder_new ();
  g_autoptr (GStrvBuilder) variant_builder = g_strv_builder_new ();
  g_autoptr (GStrvBuilder) display_builder = g_strv_builder_new ();
  g_autoptr (GStrvBuilder) short_builder = g_strv_builder_new ();
  g_auto (GStrv) layout_strv = NULL;
  g_auto (GStrv) variant_strv = NULL;
  gboolean has_locale = FALSE;

  for (guint i = 0; i < group->layouts->len; i++)
    {
      LayoutInfo *info = g_ptr_array_index (group->layouts, i);

      g_strv_builder_add (layout_builder, info->layout);
      g_strv_builder_add (variant_builder, info->variant);
      g_strv_builder_add (display_builder, info->display_name);
      g_strv_builder_add (short_builder, info->short_name);

      if (keyboard_manager_is_locale_layout (self, info->layout, info->variant))
        has_locale = TRUE;
    }

  if (!has_locale)
    {
      g_strv_builder_add (layout_builder, self->locale_layout);
      g_strv_builder_add (variant_builder, self->locale_variant);
    }

  layout_strv = g_strv_builder_end (layout_builder);
  variant_strv = g_strv_builder_end (variant_builder);
  *layouts = g_strjoinv (",", layout_strv);
  *variants = g_strjoinv (",", variant_strv);
  *display_names = g_strv_builder_end (display_builder);
  *short_names = g_strv_builder_end (short_builder);
}

static void
on_keymap_set (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!meta_backend_set_keymap_finish (META_BACKEND (source), result, &error))
    g_warning ("Input sources: could not set the keymap: %s", error->message);
}

static void
keyboard_manager_apply (ShellInputKeyboardManager *self,
                        const char                *id)
{
  LayoutInfo *info = g_hash_table_lookup (self->layout_infos, id);
  g_autofree char *options = NULL;
  g_autofree char *layouts = NULL;
  g_autofree char *variants = NULL;
  g_auto (GStrv) display_names = NULL;
  g_auto (GStrv) short_names = NULL;
  gboolean recreate;

  if (!info)
    return;

  options = self->xkb_options ? g_strjoinv (",", self->xkb_options) : g_strdup ("");
  build_group_strings (self, info->group, &layouts, &variants, &display_names, &short_names);

  if (!self->current_keymap ||
      g_strcmp0 (self->current_keymap->layouts, layouts) != 0 ||
      g_strcmp0 (self->current_keymap->variants, variants) != 0 ||
      g_strcmp0 (self->current_keymap->options, options) != 0 ||
      g_strcmp0 (self->current_keymap->model, self->xkb_model) != 0)
    {
      current_keymap_free (self->current_keymap);
      self->current_keymap = g_new0 (CurrentKeymap, 1);
      self->current_keymap->layouts = g_strdup (layouts);
      self->current_keymap->variants = g_strdup (variants);
      self->current_keymap->options = g_strdup (options);
      self->current_keymap->model = g_strdup (self->xkb_model);
      recreate = TRUE;
    }
  else
    {
      recreate = keyboard_manager_is_external (self);
    }

  if (recreate)
    {
      g_clear_pointer (&self->our_keymap_description, meta_keymap_description_unref);
      self->our_keymap_description =
        meta_keymap_description_new_from_rules (self->current_keymap->model,
                                                self->current_keymap->layouts,
                                                self->current_keymap->variants,
                                                self->current_keymap->options,
                                                display_names, short_names);
    }

  if (recreate || !self->current || self->current->group_index != info->group_index)
    meta_backend_set_keymap_async (shell_global_get_backend (shell_global_get ()), self->our_keymap_description,
                                   info->group_index, NULL, on_keymap_set, NULL);

  self->current = info;
}

static void
keyboard_manager_reapply (ShellInputKeyboardManager *self)
{
  if (!self->current)
    return;

  keyboard_manager_apply (self, self->current->id);
}

static void
keyboard_manager_set_user_layouts (ShellInputKeyboardManager *self,
                                   GPtrArray                 *ids)
{
  LayoutGroup *group = NULL;

  self->current = NULL;
  g_hash_table_remove_all (self->layout_infos);
  g_ptr_array_set_size (self->groups, 0);

  for (guint i = 0; i < ids->len; i++)
    {
      const char *id = g_ptr_array_index (ids, i);
      const char *display_name, *short_name, *layout, *variant;
      LayoutInfo *info;

      if (g_hash_table_contains (self->layout_infos, id) ||
          !gnome_xkb_info_get_layout_info (get_xkb_info (), id, &display_name, &short_name,
                                           &layout, &variant))
        continue;

      info = g_new0 (LayoutInfo, 1);
      info->id = g_strdup (id);
      info->layout = g_strdup (layout);
      info->variant = g_strdup (variant ? variant : "");
      info->display_name = g_strdup (display_name);
      info->short_name = g_strdup (short_name);
      g_hash_table_insert (self->layout_infos, info->id, info);
    }

  for (guint i = 0; i < ids->len; i++)
    {
      LayoutInfo *info = g_hash_table_lookup (self->layout_infos, g_ptr_array_index (ids, i));
      gboolean is_locale, has_locale = FALSE;

      if (!info || info->group)
        continue;

      is_locale = keyboard_manager_is_locale_layout (self, info->layout, info->variant);
      for (guint j = 0; group && j < group->layouts->len; j++)
        {
          LayoutInfo *other = g_ptr_array_index (group->layouts, j);

          if (keyboard_manager_is_locale_layout (self, other->layout, other->variant))
            has_locale = TRUE;
        }

      /* Leave one slot free in the group if it lacks the locale's layout,
       * so a layout with the symbols of the UI language fits. */
      if (!group || group->layouts->len == MAX_LAYOUTS_PER_GROUP ||
          (group->layouts->len == MAX_LAYOUTS_PER_GROUP - 1 && !has_locale && !is_locale))
        {
          group = g_new0 (LayoutGroup, 1);
          group->layouts = g_ptr_array_new ();
          g_ptr_array_add (self->groups, group);
        }

      info->group_index = group->layouts->len;
      info->group = group;
      g_ptr_array_add (group->layouts, info);
    }
}

static void
keyboard_manager_set_keyboard_options (ShellInputKeyboardManager *self,
                                       const char                * const *options)
{
  g_strfreev (self->xkb_options);
  self->xkb_options = g_strdupv ((GStrv) options);
}

static void
keyboard_manager_set_keyboard_model (ShellInputKeyboardManager *self,
                                     const char                *model)
{
  g_free (self->xkb_model);
  self->xkb_model = g_strdup (model);
}

static void
on_backend_keymap_changed (ShellInputKeyboardManager *self)
{
  g_clear_pointer (&self->keymap_description, meta_keymap_description_unref);
  self->keymap_description = meta_backend_get_keymap_description (shell_global_get_backend (shell_global_get ()));
  if (self->keymap_description)
    meta_keymap_description_ref (self->keymap_description);

  g_signal_emit (self, keyboard_signals[KEYMAP_CHANGED], 0);
}

static void
on_backend_layout_group_changed (ShellInputKeyboardManager *self)
{
  g_signal_emit (self, keyboard_signals[KEYMAP_CHANGED], 0);
}

static MetaKeymapDescription *
on_reset_keymap_description (MetaBackend               *backend,
                             ShellInputKeyboardManager *self)
{
  return self->our_keymap_description
         ? meta_keymap_description_ref (self->our_keymap_description) : NULL;
}

static guint
on_reset_keymap_layout_index (MetaBackend               *backend,
                              ShellInputKeyboardManager *self)
{
  return self->current ? self->current->group_index : 0;
}

static void
keyboard_manager_finalize (GObject *object)
{
  ShellInputKeyboardManager *self = SHELL_KEYBOARD_MANAGER (object);

  g_hash_table_unref (self->layout_infos);
  g_ptr_array_unref (self->groups);
  current_keymap_free (self->current_keymap);
  g_strfreev (self->xkb_options);
  g_free (self->xkb_model);
  g_free (self->locale_layout);
  g_free (self->locale_variant);
  g_clear_pointer (&self->keymap_description, meta_keymap_description_unref);
  g_clear_pointer (&self->our_keymap_description, meta_keymap_description_unref);

  G_OBJECT_CLASS (keyboard_manager_parent_class)->finalize (object);
}

static void
keyboard_manager_class_init (ShellInputKeyboardManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = keyboard_manager_finalize;

  keyboard_signals[KEYMAP_CHANGED] =
    g_signal_new ("keymap-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
keyboard_manager_init (ShellInputKeyboardManager *self)
{
  MetaBackend *meta_backend = shell_global_get_backend (shell_global_get ());

  self->layout_infos = g_hash_table_new_full (g_str_hash, g_str_equal, NULL,
                                              (GDestroyNotify) layout_info_free);
  self->groups = g_ptr_array_new_with_free_func ((GDestroyNotify) layout_group_free);
  self->xkb_options = g_new0 (char *, 1);
  keyboard_manager_init_locale_layout (self);

  g_signal_connect_object (meta_backend, "keymap-changed",
                           G_CALLBACK (on_backend_keymap_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (meta_backend, "keymap-layout-group-changed",
                           G_CALLBACK (on_backend_layout_group_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (meta_backend, "reset-keymap-description",
                           G_CALLBACK (on_reset_keymap_description), self, 0);
  g_signal_connect_object (meta_backend, "reset-keymap-layout-index",
                           G_CALLBACK (on_reset_keymap_layout_index), self, 0);
}

static ShellInputKeyboardManager *
keyboard_manager_get_default (void)
{
  static ShellInputKeyboardManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_KEYBOARD_MANAGER, NULL);

  return instance;
}

/* ---------------------------------------------------------------------- */
/* CandidatePopup: the IBus preedit, auxiliary text and candidates         */

#define MAX_CANDIDATES_PER_PAGE 16

static const char * const default_index_labels[] = {
  "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
  "a", "b", "c", "d", "e", "f",
};

#define SHELL_TYPE_CANDIDATE_AREA (candidate_area_get_type ())
G_DECLARE_FINAL_TYPE (ShellImeCandidateArea, candidate_area, SHELL, CANDIDATE_AREA, StBoxLayout)

struct _ShellImeCandidateArea
{
  StBoxLayout parent_instance;

  ClutterActor *boxes[MAX_CANDIDATES_PER_PAGE];
  StLabel *index_labels[MAX_CANDIDATES_PER_PAGE];
  StLabel *candidate_labels[MAX_CANDIDATES_PER_PAGE];
  ClutterActor *button_box;
  StButton *previous_button;
  StButton *next_button;

  int orientation;
  int cursor_position;
};

G_DEFINE_FINAL_TYPE (ShellImeCandidateArea, candidate_area, ST_TYPE_BOX_LAYOUT)

enum
{
  CANDIDATE_CLICKED,
  CURSOR_DOWN,
  CURSOR_UP,
  NEXT_PAGE,
  PREVIOUS_PAGE,
  N_AREA_SIGNALS
};
static guint area_signals[N_AREA_SIGNALS];

static void
on_candidate_click (ClutterAction         *gesture,
                    ShellImeCandidateArea *self)
{
  ClutterActor *box = clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (gesture));
  ClutterPressGesture *press = CLUTTER_PRESS_GESTURE (gesture);

  for (guint i = 0; i < MAX_CANDIDATES_PER_PAGE; i++)
    {
      if (self->boxes[i] == box)
        g_signal_emit (self, area_signals[CANDIDATE_CLICKED], 0, i,
                       clutter_press_gesture_get_button (press),
                       clutter_press_gesture_get_state (press));
    }
}

static void
on_candidate_scroll (ClutterAction         *controller,
                     ClutterSprite         *sprite,
                     ClutterInputDevice    *source,
                     double                dx,
                     double                dy,
                     ShellImeCandidateArea *self)
{
  if (dy < 0)
    g_signal_emit (self, area_signals[CURSOR_UP], 0);
  else if (dy > 0)
    g_signal_emit (self, area_signals[CURSOR_DOWN], 0);
}

static void
on_previous_page (ShellImeCandidateArea *self)
{
  g_signal_emit (self, area_signals[PREVIOUS_PAGE], 0);
}

static void
on_next_page (ShellImeCandidateArea *self)
{
  g_signal_emit (self, area_signals[NEXT_PAGE], 0);
}

static void
candidate_area_set_orientation (ShellImeCandidateArea *self,
                                int                   orientation)
{
  if (self->orientation == orientation)
    return;

  self->orientation = orientation;

  if (orientation == IBUS_ORIENTATION_HORIZONTAL)
    {
      st_box_layout_set_orientation (ST_BOX_LAYOUT (self), CLUTTER_ORIENTATION_HORIZONTAL);
      st_widget_remove_style_class_name (ST_WIDGET (self), "vertical");
      st_widget_add_style_class_name (ST_WIDGET (self), "horizontal");
      st_button_set_icon_name (self->previous_button, "go-previous-symbolic");
      st_button_set_icon_name (self->next_button, "go-next-symbolic");
    }
  else  /* VERTICAL || SYSTEM */
    {
      st_box_layout_set_orientation (ST_BOX_LAYOUT (self), CLUTTER_ORIENTATION_VERTICAL);
      st_widget_add_style_class_name (ST_WIDGET (self), "vertical");
      st_widget_remove_style_class_name (ST_WIDGET (self), "horizontal");
      st_button_set_icon_name (self->previous_button, "go-up-symbolic");
      st_button_set_icon_name (self->next_button, "go-down-symbolic");
    }
}

static void
candidate_area_set_candidates (ShellImeCandidateArea *self,
                               GPtrArray             *indexes,
                               GPtrArray             *candidates,
                               int                   cursor_position,
                               gboolean              cursor_visible)
{
  for (guint i = 0; i < MAX_CANDIDATES_PER_PAGE; i++)
    {
      gboolean visible = i < candidates->len;
      const char *index = NULL;

      shell_actor_set_visible (self->boxes[i], visible);
      if (!visible)
        continue;

      if (i < indexes->len)
        index = g_ptr_array_index (indexes, i);
      st_label_set_text (self->index_labels[i],
                         index && *index ? index : default_index_labels[i]);
      st_label_set_text (self->candidate_labels[i], g_ptr_array_index (candidates, i));
    }

  st_widget_remove_style_pseudo_class (ST_WIDGET (self->boxes[self->cursor_position]), "selected");
  self->cursor_position = CLAMP (cursor_position, 0, MAX_CANDIDATES_PER_PAGE - 1);
  if (cursor_visible)
    st_widget_add_style_pseudo_class (ST_WIDGET (self->boxes[self->cursor_position]), "selected");
}

static void
candidate_area_update_buttons (ShellImeCandidateArea *self,
                               gboolean              wraps_around,
                               int                   page,
                               int                   n_pages)
{
  if (n_pages < 2)
    {
      clutter_actor_hide (self->button_box);
      return;
    }

  clutter_actor_show (self->button_box);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->previous_button), wraps_around || page > 0);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->next_button), wraps_around || page < n_pages - 1);
}

static void
candidate_area_class_init (ShellImeCandidateAreaClass *klass)
{
  GType type = G_TYPE_FROM_CLASS (klass);

  area_signals[CANDIDATE_CLICKED] =
    g_signal_new ("candidate-clicked", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 3, G_TYPE_UINT, G_TYPE_UINT, CLUTTER_TYPE_MODIFIER_TYPE);
  area_signals[CURSOR_DOWN] =
    g_signal_new ("cursor-down", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  area_signals[CURSOR_UP] =
    g_signal_new ("cursor-up", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  area_signals[NEXT_PAGE] =
    g_signal_new ("next-page", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  area_signals[PREVIOUS_PAGE] =
    g_signal_new ("previous-page", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
candidate_area_init (ShellImeCandidateArea *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterAction *scroll;

  for (guint i = 0; i < MAX_CANDIDATES_PER_PAGE; i++)
    {
      ClutterAction *click;

      self->boxes[i] = g_object_new (ST_TYPE_BOX_LAYOUT,
                                     "style-class", "candidate-box",
                                     "reactive", TRUE,
                                     "track-hover", TRUE,
                                     NULL);
      self->index_labels[i] = g_object_new (ST_TYPE_LABEL, "style-class", "candidate-index", NULL);
      self->candidate_labels[i] = g_object_new (ST_TYPE_LABEL, "style-class", "candidate-label", NULL);
      clutter_actor_add_child (self->boxes[i], CLUTTER_ACTOR (self->index_labels[i]));
      clutter_actor_add_child (self->boxes[i], CLUTTER_ACTOR (self->candidate_labels[i]));
      clutter_actor_add_child (actor, self->boxes[i]);

      click = clutter_click_gesture_new ();
      g_signal_connect (click, "recognize", G_CALLBACK (on_candidate_click), self);
      clutter_actor_add_action (self->boxes[i], click);
    }

  self->button_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                   "style-class", "candidate-page-button-box",
                                   NULL);

  self->previous_button = g_object_new (ST_TYPE_BUTTON,
                                        "style-class", "candidate-page-button candidate-page-button-previous button",
                                        "x-expand", TRUE,
                                        NULL);
  clutter_actor_add_child (self->button_box, CLUTTER_ACTOR (self->previous_button));

  self->next_button = g_object_new (ST_TYPE_BUTTON,
                                    "style-class", "candidate-page-button candidate-page-button-next button",
                                    "x-expand", TRUE,
                                    NULL);
  clutter_actor_add_child (self->button_box, CLUTTER_ACTOR (self->next_button));

  clutter_actor_add_child (actor, self->button_box);

  g_signal_connect_swapped (self->previous_button, "clicked", G_CALLBACK (on_previous_page), self);
  g_signal_connect_swapped (self->next_button, "clicked", G_CALLBACK (on_next_page), self);

  self->orientation = -1;
  self->cursor_position = 0;

  scroll = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_DISCRETE |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL);
  g_signal_connect (scroll, "scroll", G_CALLBACK (on_candidate_scroll), self);
  clutter_actor_add_action (actor, scroll);
}

#define SHELL_TYPE_CANDIDATE_POPUP (candidate_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellImeCandidatePopup, candidate_popup, SHELL, CANDIDATE_POPUP, ShellBoxPointer)

struct _ShellImeCandidatePopup
{
  ShellBoxPointer parent_instance;

  ClutterActor *dummy_cursor;
  StLabel *preedit_text;
  StLabel *aux_text;
  ShellImeCandidateArea *candidate_area;

  IBusPanelService *panel_service;
  ShellIBusManager *manager;
};

G_DEFINE_FINAL_TYPE (ShellImeCandidatePopup, candidate_popup, SHELL_TYPE_BOX_POINTER)

static void ibus_manager_suggestions_reset   (ShellIBusManager *self);
static void ibus_manager_suggestions_visible (ShellIBusManager *self,
                                              gboolean          visible);
static void ibus_manager_suggestion_added    (ShellIBusManager *self,
                                              const char       *text,
                                              guint             index);
static gboolean ibus_manager_get_keyboard_visible (ShellIBusManager *self);

static void
candidate_popup_close (ShellImeCandidatePopup *self)
{
  shell_box_pointer_close (SHELL_BOX_POINTER (self), SHELL_POPUP_ANIMATION_NONE, NULL, NULL);
}

static void
candidate_popup_update_visibility (ShellImeCandidatePopup *self)
{
  gboolean visible = !ibus_manager_get_keyboard_visible (self->manager) &&
                     (clutter_actor_is_visible (CLUTTER_ACTOR (self->preedit_text)) ||
                      clutter_actor_is_visible (CLUTTER_ACTOR (self->aux_text)) ||
                      clutter_actor_is_visible (CLUTTER_ACTOR (self->candidate_area)));

  if (visible)
    {
      shell_box_pointer_set_source_actor (SHELL_BOX_POINTER (self), self->dummy_cursor, 0);
      shell_box_pointer_open (SHELL_BOX_POINTER (self), SHELL_POPUP_ANIMATION_NONE, NULL, NULL);
    }
  else
    {
      candidate_popup_close (self);
    }
}

static void
candidate_popup_set_dummy_cursor_geometry (ShellImeCandidatePopup *self,
                                           float                  x,
                                           float                  y,
                                           float                  w,
                                           float                  h)
{
  clutter_actor_set_position (self->dummy_cursor, roundf (x), roundf (y));
  clutter_actor_set_size (self->dummy_cursor, roundf (w), roundf (h));

  if (clutter_actor_is_visible (CLUTTER_ACTOR (self)))
    shell_box_pointer_set_source_actor (SHELL_BOX_POINTER (self), self->dummy_cursor, 0);
}

static void
on_set_cursor_location (IBusPanelService       *service,
                        int                    x,
                        int                    y,
                        int                    w,
                        int                    h,
                        ShellImeCandidatePopup *self)
{
  MetaWindow *focus_window = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  MtkRectangle rect = { x, y, w, h };

  if (!clutter_stage_get_key_focus (stage) && focus_window)
    meta_window_protocol_to_stage_rect (focus_window, &rect, &rect);

  candidate_popup_set_dummy_cursor_geometry (self, rect.x, rect.y, rect.width, rect.height);
}

static void
on_set_cursor_location_relative (IBusPanelService       *service,
                                 int                    x,
                                 int                    y,
                                 int                    w,
                                 int                    h,
                                 ShellImeCandidatePopup *self)
{
  MetaWindow *focus_window = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));
  MtkRectangle rect = { x, y, w, h };
  ClutterActor *window_actor;
  float scale;

  if (!focus_window)
    return;

  meta_window_protocol_to_stage_rect (focus_window, &rect, &rect);
  window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (focus_window));
  /* IBus GtkIMModule cannot get the shell scale. */
  scale = clutter_actor_get_resource_scale (window_actor);
  candidate_popup_set_dummy_cursor_geometry (self,
                                             clutter_actor_get_x (window_actor) + rect.x / scale,
                                             clutter_actor_get_y (window_actor) + rect.y / scale,
                                             rect.width / scale,
                                             rect.height / scale);
}

static void
set_text_attributes (ClutterText  *clutter_text,
                     IBusAttrList *attrs)
{
  IBusAttribute *attr;

  for (guint i = 0; (attr = ibus_attr_list_get (attrs, i)); i++)
    {
      if (ibus_attribute_get_attr_type (attr) == IBUS_ATTR_TYPE_BACKGROUND)
        clutter_text_set_selection (clutter_text,
                                    ibus_attribute_get_start_index (attr),
                                    ibus_attribute_get_end_index (attr));
    }
}

static void
on_update_preedit_text (IBusPanelService       *service,
                        IBusText               *text,
                        guint                  cursor_position,
                        gboolean               visible,
                        ShellImeCandidatePopup *self)
{
  IBusAttrList *attrs;

  shell_actor_set_visible (CLUTTER_ACTOR (self->preedit_text), visible);
  candidate_popup_update_visibility (self);

  st_label_set_text (self->preedit_text, ibus_text_get_text (text));

  attrs = ibus_text_get_attributes (text);
  if (attrs)
    set_text_attributes (CLUTTER_TEXT (st_label_get_clutter_text (self->preedit_text)), attrs);
}

static void
on_show_preedit_text (ShellImeCandidatePopup *self)
{
  clutter_actor_show (CLUTTER_ACTOR (self->preedit_text));
  candidate_popup_update_visibility (self);
}

static void
on_hide_preedit_text (ShellImeCandidatePopup *self)
{
  clutter_actor_hide (CLUTTER_ACTOR (self->preedit_text));
  candidate_popup_update_visibility (self);
}

static void
on_update_auxiliary_text (IBusPanelService       *service,
                          IBusText               *text,
                          gboolean               visible,
                          ShellImeCandidatePopup *self)
{
  shell_actor_set_visible (CLUTTER_ACTOR (self->aux_text), visible);
  candidate_popup_update_visibility (self);

  st_label_set_text (self->aux_text, ibus_text_get_text (text));
}

static void
on_show_auxiliary_text (ShellImeCandidatePopup *self)
{
  clutter_actor_show (CLUTTER_ACTOR (self->aux_text));
  candidate_popup_update_visibility (self);
}

static void
on_hide_auxiliary_text (ShellImeCandidatePopup *self)
{
  clutter_actor_hide (CLUTTER_ACTOR (self->aux_text));
  candidate_popup_update_visibility (self);
}

static void
on_update_lookup_table (IBusPanelService       *service,
                        IBusLookupTable        *table,
                        gboolean               visible,
                        ShellImeCandidatePopup *self)
{
  g_autoptr (GPtrArray) indexes = g_ptr_array_new ();
  g_autoptr (GPtrArray) candidates = g_ptr_array_new ();
  guint n_candidates, cursor_pos, page_size, start_index, end_index;
  int n_pages, page;
  IBusText *index_label;

  shell_actor_set_visible (CLUTTER_ACTOR (self->candidate_area), visible);
  candidate_popup_update_visibility (self);

  n_candidates = ibus_lookup_table_get_number_of_candidates (table);
  cursor_pos = ibus_lookup_table_get_cursor_pos (table);
  page_size = MAX (ibus_lookup_table_get_page_size (table), 1);
  n_pages = (n_candidates + page_size - 1) / page_size;
  page = cursor_pos == 0 ? 0 : cursor_pos / page_size;
  start_index = page * page_size;
  end_index = MIN ((page + 1) * page_size, n_candidates);

  for (guint i = 0; (index_label = ibus_lookup_table_get_label (table, i)); i++)
    g_ptr_array_add (indexes, (gpointer) ibus_text_get_text (index_label));

  ibus_manager_suggestions_reset (self->manager);
  ibus_manager_suggestions_visible (self->manager, visible);

  for (guint i = start_index; i < end_index && candidates->len < MAX_CANDIDATES_PER_PAGE; i++)
    {
      const char *text = ibus_text_get_text (ibus_lookup_table_get_candidate (table, i));

      g_ptr_array_add (candidates, (gpointer) text);
      ibus_manager_suggestion_added (self->manager, text, i);
    }

  candidate_area_set_candidates (self->candidate_area, indexes, candidates,
                                 cursor_pos % page_size,
                                 ibus_lookup_table_is_cursor_visible (table));
  candidate_area_set_orientation (self->candidate_area, ibus_lookup_table_get_orientation (table));
  candidate_area_update_buttons (self->candidate_area, ibus_lookup_table_is_round (table),
                                 page, n_pages);
}

static void
on_show_lookup_table (ShellImeCandidatePopup *self)
{
  ibus_manager_suggestions_visible (self->manager, TRUE);
  clutter_actor_show (CLUTTER_ACTOR (self->candidate_area));
  candidate_popup_update_visibility (self);
}

static void
on_hide_lookup_table (ShellImeCandidatePopup *self)
{
  ibus_manager_suggestions_visible (self->manager, FALSE);
  clutter_actor_hide (CLUTTER_ACTOR (self->candidate_area));
  candidate_popup_update_visibility (self);
}

static void
on_popup_focus_out (ShellImeCandidatePopup *self)
{
  candidate_popup_close (self);
  ibus_manager_suggestions_reset (self->manager);
}

static void
on_area_previous_page (ShellImeCandidatePopup *self)
{
  if (self->panel_service)
    ibus_panel_service_page_up (self->panel_service);
}

static void
on_area_next_page (ShellImeCandidatePopup *self)
{
  if (self->panel_service)
    ibus_panel_service_page_down (self->panel_service);
}

static void
on_area_cursor_up (ShellImeCandidatePopup *self)
{
  if (self->panel_service)
    ibus_panel_service_cursor_up (self->panel_service);
}

static void
on_area_cursor_down (ShellImeCandidatePopup *self)
{
  if (self->panel_service)
    ibus_panel_service_cursor_down (self->panel_service);
}

static void
on_area_candidate_clicked (ShellImeCandidateArea  *area,
                           guint                  index,
                           guint                  button,
                           ClutterModifierType    state,
                           ShellImeCandidatePopup *self)
{
  if (self->panel_service)
    ibus_panel_service_candidate_clicked (self->panel_service, index, button, state);
}

static void
candidate_popup_set_panel_service (ShellImeCandidatePopup *self,
                                   IBusPanelService       *service)
{
  if (self->panel_service)
    g_signal_handlers_disconnect_by_data (self->panel_service, self);
  g_set_object (&self->panel_service, service);

  if (!service)
    return;

  g_signal_connect (service, "set-cursor-location", G_CALLBACK (on_set_cursor_location), self);
  /* Only recent IBus versions have this one, for Wayland clients. */
  if (g_signal_lookup ("set-cursor-location-relative", G_OBJECT_TYPE (service)))
    g_signal_connect (service, "set-cursor-location-relative",
                      G_CALLBACK (on_set_cursor_location_relative), self);
  g_signal_connect (service, "update-preedit-text", G_CALLBACK (on_update_preedit_text), self);
  g_signal_connect_swapped (service, "show-preedit-text", G_CALLBACK (on_show_preedit_text), self);
  g_signal_connect_swapped (service, "hide-preedit-text", G_CALLBACK (on_hide_preedit_text), self);
  g_signal_connect (service, "update-auxiliary-text", G_CALLBACK (on_update_auxiliary_text), self);
  g_signal_connect_swapped (service, "show-auxiliary-text", G_CALLBACK (on_show_auxiliary_text), self);
  g_signal_connect_swapped (service, "hide-auxiliary-text", G_CALLBACK (on_hide_auxiliary_text), self);
  g_signal_connect (service, "update-lookup-table", G_CALLBACK (on_update_lookup_table), self);
  g_signal_connect_swapped (service, "show-lookup-table", G_CALLBACK (on_show_lookup_table), self);
  g_signal_connect_swapped (service, "hide-lookup-table", G_CALLBACK (on_hide_lookup_table), self);
  g_signal_connect_swapped (service, "focus-out", G_CALLBACK (on_popup_focus_out), self);
}

static void
candidate_popup_dispose (GObject *object)
{
  candidate_popup_set_panel_service (SHELL_CANDIDATE_POPUP (object), NULL);

  G_OBJECT_CLASS (candidate_popup_parent_class)->dispose (object);
}

static void
candidate_popup_class_init (ShellImeCandidatePopupClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = candidate_popup_dispose;
}

static void
candidate_popup_init (ShellImeCandidatePopup *self)
{
}

static ShellImeCandidatePopup *
candidate_popup_new (ShellIBusManager *manager)
{
  MetaCompositor *compositor = shell_global_get_compositor (shell_global_get ());
  ClutterActor *input_panel_group = meta_compositor_get_input_panel_group (compositor);
  ShellImeCandidatePopup *self = g_object_new (SHELL_TYPE_CANDIDATE_POPUP,
                                       "arrow-side", ST_SIDE_TOP,
                                       "visible", FALSE,
                                       "style-class", "candidate-popup-boxpointer",
                                       NULL);
  ClutterActor *box;

  self->manager = manager;

  self->dummy_cursor = g_object_new (CLUTTER_TYPE_ACTOR, "opacity", 0, NULL);
  clutter_actor_add_child (input_panel_group, self->dummy_cursor);
  clutter_actor_add_child (input_panel_group, CLUTTER_ACTOR (self));

  box = g_object_new (ST_TYPE_BOX_LAYOUT,
                      "style-class", "candidate-popup-content",
                      "orientation", CLUTTER_ORIENTATION_VERTICAL,
                      NULL);
  st_bin_set_child (shell_box_pointer_get_bin (SHELL_BOX_POINTER (self)), box);

  self->preedit_text = g_object_new (ST_TYPE_LABEL,
                                     "style-class", "candidate-popup-text",
                                     "visible", FALSE,
                                     NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->preedit_text));

  self->aux_text = g_object_new (ST_TYPE_LABEL,
                                 "style-class", "candidate-popup-text",
                                 "visible", FALSE,
                                 NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->aux_text));

  self->candidate_area = g_object_new (SHELL_TYPE_CANDIDATE_AREA,
                                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                       "reactive", TRUE,
                                       "visible", FALSE,
                                       NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->candidate_area));

  g_signal_connect_swapped (self->candidate_area, "previous-page",
                            G_CALLBACK (on_area_previous_page), self);
  g_signal_connect_swapped (self->candidate_area, "next-page",
                            G_CALLBACK (on_area_next_page), self);
  g_signal_connect_swapped (self->candidate_area, "cursor-up",
                            G_CALLBACK (on_area_cursor_up), self);
  g_signal_connect_swapped (self->candidate_area, "cursor-down",
                            G_CALLBACK (on_area_cursor_down), self);
  g_signal_connect (self->candidate_area, "candidate-clicked",
                    G_CALLBACK (on_area_candidate_clicked), self);

  return self;
}

/* ---------------------------------------------------------------------- */
/* ShellIBusManager                                                       */

struct _ShellIBusManager
{
  GObject parent_instance;

  IBusBus *ibus;
  IBusPanelService *panel_service;
  ShellImeCandidatePopup *candidate_popup;
  GHashTable *engines;        /* name -> IBusEngineDesc */
  gboolean ready;
  gulong register_properties_id;
  char *current_engine_name;
  guint preload_engines_id;
  GStrv preload_ids;
  GCancellable *cancellable;

  gboolean systemd_checked;
  gboolean is_systemd_service;

  gboolean osk_completion;
  char *pre_osk_engine;
  gboolean keyboard_visible;
};

G_DEFINE_FINAL_TYPE (ShellIBusManager, shell_ibus_manager, G_TYPE_OBJECT)

enum
{
  IBUS_READY,
  PROPERTIES_REGISTERED,
  PROPERTY_UPDATED,
  SET_CONTENT_TYPE,
  SET_CURSOR_LOCATION,
  FOCUS_IN,
  FOCUS_OUT,
  SUGGESTIONS_RESET,
  SUGGESTIONS_VISIBLE,
  SUGGESTION_ADDED,
  N_IBUS_SIGNALS
};
static guint ibus_signals[N_IBUS_SIGNALS];

static void
ibus_manager_suggestions_reset (ShellIBusManager *self)
{
  g_signal_emit (self, ibus_signals[SUGGESTIONS_RESET], 0);
}

static void
ibus_manager_suggestions_visible (ShellIBusManager *self,
                                  gboolean          visible)
{
  g_signal_emit (self, ibus_signals[SUGGESTIONS_VISIBLE], 0, visible);
}

static void
ibus_manager_suggestion_added (ShellIBusManager *self,
                               const char       *text,
                               guint             index)
{
  g_signal_emit (self, ibus_signals[SUGGESTION_ADDED], 0, text, index);
}

static gboolean
ibus_manager_get_keyboard_visible (ShellIBusManager *self)
{
  return self->keyboard_visible;
}

/**
 * shell_ibus_manager_set_keyboard_visible:
 * @self: a #ShellIBusManager
 * @visible: whether the on-screen keyboard is shown
 *
 * The candidate popup stays hidden while the on-screen keyboard shows the
 * candidates as suggestions.
 */
void
shell_ibus_manager_set_keyboard_visible (ShellIBusManager *self,
                                         gboolean          visible)
{
  g_return_if_fail (SHELL_IS_IBUS_MANAGER (self));

  self->keyboard_visible = visible;
}

/**
 * shell_ibus_manager_candidate_clicked:
 * @self: a #ShellIBusManager
 * @index: the candidate's index in the lookup table
 *
 * Picks a candidate, as a click on it would.
 */
void
shell_ibus_manager_candidate_clicked (ShellIBusManager *self,
                                      guint             index)
{
  g_return_if_fail (SHELL_IS_IBUS_MANAGER (self));

  if (self->panel_service)
    ibus_panel_service_candidate_clicked (self->panel_service, index, 1, 0);
}

static void
ibus_manager_spawn (ShellIBusManager   *self,
                    const char * const *extra_args)
{
  g_autoptr (GAppLaunchContext) context =
    shell_global_create_app_launch_context (shell_global_get (), 0, -1);
  g_auto (GStrv) env = g_app_launch_context_get_environment (context);
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) argv = NULL;
  g_autoptr (GError) error = NULL;
  GPid pid;

  g_strv_builder_add_many (builder, "ibus-daemon", "--panel", "disable", NULL);
  if (extra_args)
    g_strv_builder_addv (builder, (const char **) extra_args);
  argv = g_strv_builder_end (builder);

  /* DO_NOT_REAP_CHILD avoids a double fork internally, since
   * ibus-daemon refuses to start with init as its parent. */
  pid = shell_util_spawn_async (NULL, (const char * const *) argv, (const char * const *) env,
                                G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, &error);
  if (pid <= 0)
    {
      g_message ("Input sources: failed to launch ibus-daemon: %s", error ? error->message : "unknown error");
      return;
    }

  g_child_watch_add (pid, (GChildWatchFunc) g_spawn_close_pid, NULL);
}

typedef struct
{
  ShellIBusManager *self;
  GStrv args;
} SpawnRequest;

static void
on_systemd_unit_checked (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  SpawnRequest *request = user_data;
  ShellIBusManager *self = request->self;

  self->is_systemd_service = shell_util_systemd_unit_exists_finish (result, NULL);
  self->systemd_checked = TRUE;

  if (!self->is_systemd_service)
    ibus_manager_spawn (self, (const char * const *) request->args);

  g_object_unref (self);
  g_strfreev (request->args);
  g_free (request);
}

/* Starts ibus-daemon unless systemd manages it. */
static void
ibus_manager_queue_spawn (ShellIBusManager   *self,
                          const char * const *args)
{
  SpawnRequest *request;

  if (self->systemd_checked)
    {
      if (!self->is_systemd_service)
        ibus_manager_spawn (self, args);
      return;
    }

  request = g_new0 (SpawnRequest, 1);
  request->self = g_object_ref (self);
  request->args = g_strdupv ((GStrv) args);
  shell_util_systemd_unit_exists (IBUS_SYSTEMD_SERVICE, NULL, on_systemd_unit_checked, request);
}

/**
 * shell_ibus_manager_restart_daemon:
 * @self: a #ShellIBusManager
 * @extra_args: (array zero-terminated=1) (nullable): more ibus-daemon arguments
 */
void
shell_ibus_manager_restart_daemon (ShellIBusManager   *self,
                                   const char * const *extra_args)
{
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) args = NULL;

  g_return_if_fail (SHELL_IS_IBUS_MANAGER (self));

  g_strv_builder_add (builder, "-r");
  if (extra_args)
    g_strv_builder_addv (builder, (const char **) extra_args);
  args = g_strv_builder_end (builder);

  ibus_manager_queue_spawn (self, (const char * const *) args);
}

static void
ibus_manager_update_readiness (ShellIBusManager *self)
{
  self->ready = g_hash_table_size (self->engines) > 0 && self->panel_service != NULL;
  g_signal_emit (self, ibus_signals[IBUS_READY], 0, self->ready);
}

static void
ibus_manager_clear (ShellIBusManager *self)
{
  if (self->cancellable)
    {
      g_cancellable_cancel (self->cancellable);
      g_clear_object (&self->cancellable);
    }

  g_clear_handle_id (&self->preload_engines_id, g_source_remove);
  g_clear_pointer (&self->preload_ids, g_strfreev);

  if (self->panel_service)
    {
      g_signal_handlers_disconnect_by_data (self->panel_service, self);
      ibus_object_destroy (IBUS_OBJECT (self->panel_service));
      g_clear_object (&self->panel_service);
    }

  candidate_popup_set_panel_service (self->candidate_popup, NULL);
  g_hash_table_remove_all (self->engines);
  self->ready = FALSE;
  self->register_properties_id = 0;
  g_clear_pointer (&self->current_engine_name, g_free);

  g_signal_emit (self, ibus_signals[IBUS_READY], 0, FALSE);
}

static void
on_engines_listed (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  ShellIBusManager *self = user_data;
  g_autoptr (GError) error = NULL;
  GList *engines;

  engines = ibus_bus_list_engines_async_finish (IBUS_BUS (source), result, &error);
  if (error)
    {
      if (log_unless_cancelled (error))
        ibus_manager_clear (self);
      return;
    }

  for (GList *l = engines; l; l = l->next)
    {
      IBusEngineDesc *desc = l->data;

      g_hash_table_insert (self->engines, g_strdup (ibus_engine_desc_get_name (desc)),
                           g_object_ref_sink (desc));
    }
  g_list_free (engines);

  ibus_manager_update_readiness (self);
}

static void
on_register_properties (IBusPanelService *service,
                        IBusPropList     *props,
                        ShellIBusManager *self)
{
  if (!ibus_prop_list_get (props, 0))
    return;

  g_clear_signal_handler (&self->register_properties_id, service);

  g_signal_emit (self, ibus_signals[PROPERTIES_REGISTERED], 0,
                 self->current_engine_name, props);
}

static void
ibus_manager_engine_changed (ShellIBusManager *self,
                             const char       *engine_name)
{
  if (!self->ready)
    return;

  g_free (self->current_engine_name);
  self->current_engine_name = g_strdup (engine_name);
  candidate_popup_close (self->candidate_popup);

  if (self->register_properties_id)
    return;

  self->register_properties_id =
    g_signal_connect (self->panel_service, "register-properties",
                      G_CALLBACK (on_register_properties), self);
}

static void
on_global_engine_changed (IBusBus          *bus,
                          const char       *engine_name,
                          ShellIBusManager *self)
{
  ibus_manager_engine_changed (self, engine_name);
}

static void
on_update_property (IBusPanelService *service,
                    IBusProperty     *prop,
                    ShellIBusManager *self)
{
  g_signal_emit (self, ibus_signals[PROPERTY_UPDATED], 0, self->current_engine_name, prop);
}

static void
on_panel_cursor_location (IBusPanelService *service,
                          int               x,
                          int               y,
                          int               w,
                          int               h,
                          ShellIBusManager *self)
{
  g_signal_emit (self, ibus_signals[SET_CURSOR_LOCATION], 0, x, y, w, h);
}

static void
on_panel_focus_in (IBusPanelService *service,
                   const char       *path,
                   ShellIBusManager *self)
{
  if (!g_str_has_suffix (path, "/InputContext_1"))
    g_signal_emit (self, ibus_signals[FOCUS_IN], 0);
}

static void
on_panel_focus_out (IBusPanelService *service,
                    const char       *path,
                    ShellIBusManager *self)
{
  g_signal_emit (self, ibus_signals[FOCUS_OUT], 0);
}

static void
on_panel_content_type (IBusPanelService *service,
                       guint             purpose,
                       guint             hints,
                       ShellIBusManager *self)
{
  g_signal_emit (self, ibus_signals[SET_CONTENT_TYPE], 0, purpose, hints);
}

static void
on_initial_engine (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  ShellIBusManager *self = user_data;
  IBusEngineDesc *engine;

  /* If an engine is already active we need to get its properties */
  engine = ibus_bus_get_global_engine_async_finish (IBUS_BUS (source), result, NULL);
  if (engine)
    {
      /* A new, floating description, whatever its annotation says. */
      g_object_ref_sink (engine);
      ibus_manager_engine_changed (self, ibus_engine_desc_get_name (engine));
      g_object_unref (engine);
    }
}

static void
on_panel_name_requested (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  ShellIBusManager *self = user_data;
  g_autoptr (GError) error = NULL;

  ibus_bus_request_name_async_finish (IBUS_BUS (source), result, &error);
  if (error)
    {
      if (log_unless_cancelled (error))
        ibus_manager_clear (self);
      return;
    }

  self->panel_service = ibus_panel_service_new (ibus_bus_get_connection (self->ibus));
  candidate_popup_set_panel_service (self->candidate_popup, self->panel_service);
  g_signal_connect (self->panel_service, "update-property", G_CALLBACK (on_update_property), self);
  g_signal_connect (self->panel_service, "set-cursor-location",
                    G_CALLBACK (on_panel_cursor_location), self);
  g_signal_connect (self->panel_service, "focus-in", G_CALLBACK (on_panel_focus_in), self);
  g_signal_connect (self->panel_service, "focus-out", G_CALLBACK (on_panel_focus_out), self);
  g_signal_connect (self->panel_service, "set-content-type",
                    G_CALLBACK (on_panel_content_type), self);

  ibus_manager_update_readiness (self);

  ibus_bus_get_global_engine_async (self->ibus, -1, self->cancellable, on_initial_engine, self);
}

static void
on_ibus_connected (ShellIBusManager *self)
{
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();

  ibus_bus_list_engines_async (self->ibus, -1, self->cancellable, on_engines_listed, self);
  ibus_bus_request_name_async (self->ibus, IBUS_SERVICE_PANEL,
                               IBUS_BUS_NAME_FLAG_REPLACE_EXISTING, -1,
                               self->cancellable, on_panel_name_requested, self);
}

static IBusEngineDesc *
ibus_manager_get_engine_desc (ShellIBusManager *self,
                              const char       *id)
{
  if (!self->ready)
    return NULL;

  return g_hash_table_lookup (self->engines, id);
}

static void
ibus_manager_activate_property (ShellIBusManager *self,
                                const char       *key,
                                IBusPropState     state)
{
  if (self->panel_service)
    ibus_panel_service_property_activate (self->panel_service, key, state);
}

typedef struct
{
  ShellIBusManager *self;
  GTask *task;     /* nullable, completed when the engine is set */
  GCancellable *cancellable; /* the one this call started with (nullable) */
  gboolean fallback_tried;
} SetEngine;

static void ibus_manager_do_set_engine (ShellIBusManager *self, const char *id, GTask *task);

static void
on_engine_set (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  SetEngine *data = user_data;
  g_autoptr (GError) error = NULL;

  if (!ibus_bus_set_global_engine_async_finish (IBUS_BUS (source), result, &error) &&
      log_unless_cancelled (error) && !data->fallback_tried)
    {
      data->fallback_tried = TRUE;
      ibus_bus_set_global_engine_async (IBUS_BUS (source), FALLBACK_ENGINE_ID,
                                        MAX_INPUT_SOURCE_ACTIVATION_TIME,
                                        data->cancellable, on_engine_set, data);
      return;
    }

  if (data->task)
    g_task_return_boolean (data->task, TRUE);
  g_clear_object (&data->task);
  g_clear_object (&data->cancellable);
  g_object_unref (data->self);
  g_free (data);
}

static void
ibus_manager_do_set_engine (ShellIBusManager *self,
                            const char       *id,
                            GTask            *task)
{
  SetEngine *data;

  /* Send id even if it is the current engine, because the properties can
   * be registered while there are no IBus sources on a lock screen. */
  if (!self->ready)
    {
      if (task)
        g_task_return_boolean (task, TRUE);
      return;
    }

  data = g_new0 (SetEngine, 1);
  data->self = g_object_ref (self);
  data->task = task ? g_object_ref (task) : NULL;
  /* IBus restarting clears self->cancellable: the fallback keeps this one */
  data->cancellable = self->cancellable ? g_object_ref (self->cancellable) : NULL;
  ibus_bus_set_global_engine_async (self->ibus, id, MAX_INPUT_SOURCE_ACTIVATION_TIME,
                                    data->cancellable, on_engine_set, data);
}

static void
ibus_manager_set_engine (ShellIBusManager *self,
                         const char       *id)
{
  if (self->osk_completion)
    {
      g_free (self->pre_osk_engine);
      self->pre_osk_engine = g_strdup (id);

      /* Non-xkb engines conflict with completion */
      if (!g_str_has_prefix (id, "xkb:"))
        shell_ibus_manager_set_completion_enabled (self, FALSE, NULL, NULL, NULL);
    }
  else
    {
      ibus_manager_do_set_engine (self, id, NULL);
    }
}

static gboolean
preload_engines_timeout (gpointer user_data)
{
  ShellIBusManager *self = user_data;

  ibus_bus_preload_engines_async (self->ibus, (const char * const *) self->preload_ids, -1,
                                  self->cancellable, NULL, NULL);
  g_clear_pointer (&self->preload_ids, g_strfreev);
  self->preload_engines_id = 0;

  return G_SOURCE_REMOVE;
}

static void
ibus_manager_preload_engines (ShellIBusManager *self,
                              GPtrArray        *ids)
{
  g_autoptr (GStrvBuilder) builder = NULL;
  gboolean has_booster = FALSE;

  if (!self->ibus || !self->ready)
    return;

  builder = g_strv_builder_new ();
  for (guint i = 0; i < ids->len; i++)
    {
      g_strv_builder_add (builder, g_ptr_array_index (ids, i));
      if (g_strcmp0 (g_ptr_array_index (ids, i), TYPING_BOOSTER_ENGINE) == 0)
        has_booster = TRUE;
    }
  if (!has_booster)
    g_strv_builder_add (builder, TYPING_BOOSTER_ENGINE);

  g_clear_handle_id (&self->preload_engines_id, g_source_remove);
  g_clear_pointer (&self->preload_ids, g_strfreev);
  self->preload_ids = g_strv_builder_end (builder);
  self->preload_engines_id = g_timeout_add_seconds (PRELOAD_ENGINES_DELAY_TIME,
                                                    preload_engines_timeout, self);
  g_source_set_name_by_id (self->preload_engines_id, "[nitronic-shell] input sources preload engines");
}

static void
on_completion_engine_set (GObject      *source,
                          GAsyncResult *result,
                          gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  ShellIBusManager *self = g_task_get_source_object (task);

  g_task_propagate_boolean (G_TASK (result), NULL);
  g_task_return_boolean (task, self->osk_completion);
}

/**
 * shell_ibus_manager_set_completion_enabled:
 * @self: a #ShellIBusManager
 * @enabled: whether the on-screen keyboard's word completion should be on
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable): called when done
 * @user_data: data for @callback
 *
 * Completion needs the typing-booster engine and an xkb engine to come
 * back to.
 */
void
shell_ibus_manager_set_completion_enabled (ShellIBusManager    *self,
                                           gboolean             enabled,
                                           GCancellable        *cancellable,
                                           GAsyncReadyCallback  callback,
                                           gpointer             user_data)
{
  g_autoptr (GTask) task = NULL;
  GTask *inner;

  g_return_if_fail (SHELL_IS_IBUS_MANAGER (self));

  task = g_task_new (self, cancellable, callback, user_data);

  /* Needs typing-booster available, and works on xkb engines only */
  if (enabled &&
      (!g_hash_table_contains (self->engines, TYPING_BOOSTER_ENGINE) ||
       !self->current_engine_name || !g_str_has_prefix (self->current_engine_name, "xkb:")))
    {
      g_task_return_boolean (task, FALSE);
      return;
    }

  if (self->osk_completion == enabled)
    {
      g_task_return_boolean (task, enabled);
      return;
    }

  self->osk_completion = enabled;

  inner = g_task_new (self, NULL, on_completion_engine_set, g_steal_pointer (&task));
  if (enabled)
    {
      g_free (self->pre_osk_engine);
      self->pre_osk_engine = g_strdup (self->current_engine_name);
      ibus_manager_do_set_engine (self, TYPING_BOOSTER_ENGINE, inner);
    }
  else if (self->pre_osk_engine)
    {
      g_autofree char *engine = g_steal_pointer (&self->pre_osk_engine);

      ibus_manager_do_set_engine (self, engine, inner);
    }
  else
    {
      g_task_return_boolean (inner, TRUE);
    }
  g_object_unref (inner);
}

/**
 * shell_ibus_manager_set_completion_enabled_finish:
 * @self: a #ShellIBusManager
 * @result: the result
 * @error: return location for an error
 *
 * Returns: whether completion is enabled now
 */
gboolean
shell_ibus_manager_set_completion_enabled_finish (ShellIBusManager  *self,
                                                  GAsyncResult      *result,
                                                  GError           **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

static void
shell_ibus_manager_class_init (ShellIBusManagerClass *klass)
{
  GType type = G_TYPE_FROM_CLASS (klass);

  /**
   * ShellIBusManager::ready:
   * @self: the #ShellIBusManager
   * @ready: whether IBus is connected and its engines are known
   */
  ibus_signals[IBUS_READY] =
    g_signal_new ("ready", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  ibus_signals[PROPERTIES_REGISTERED] =
    g_signal_new ("properties-registered", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_STRING, IBUS_TYPE_PROP_LIST);
  ibus_signals[PROPERTY_UPDATED] =
    g_signal_new ("property-updated", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_STRING, IBUS_TYPE_PROPERTY);
  ibus_signals[SET_CONTENT_TYPE] =
    g_signal_new ("set-content-type", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_UINT, G_TYPE_UINT);
  /**
   * ShellIBusManager::set-cursor-location:
   * @self: the #ShellIBusManager
   * @x: the text cursor's x, for X11 clients
   * @y: its y
   * @width: its width
   * @height: its height
   */
  ibus_signals[SET_CURSOR_LOCATION] =
    g_signal_new ("set-cursor-location", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 4, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT);
  ibus_signals[FOCUS_IN] =
    g_signal_new ("focus-in", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  ibus_signals[FOCUS_OUT] =
    g_signal_new ("focus-out", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  /**
   * ShellIBusManager::suggestions-reset:
   * @self: the #ShellIBusManager
   *
   * The on-screen keyboard should drop its suggestions.
   */
  ibus_signals[SUGGESTIONS_RESET] =
    g_signal_new ("suggestions-reset", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  ibus_signals[SUGGESTIONS_VISIBLE] =
    g_signal_new ("suggestions-visible", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  /**
   * ShellIBusManager::suggestion-added:
   * @self: the #ShellIBusManager
   * @text: the candidate
   * @index: its index, for shell_ibus_manager_candidate_clicked()
   */
  ibus_signals[SUGGESTION_ADDED] =
    g_signal_new ("suggestion-added", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_UINT);
}

static void
shell_ibus_manager_init (ShellIBusManager *self)
{
  ibus_init ();

  self->engines = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->candidate_popup = candidate_popup_new (self);

  self->ibus = ibus_bus_new_async ();
  g_signal_connect_swapped (self->ibus, "connected", G_CALLBACK (on_ibus_connected), self);
  g_signal_connect_swapped (self->ibus, "disconnected", G_CALLBACK (ibus_manager_clear), self);
  /* Needed to get 'global-engine-changed' emissions */
  ibus_bus_set_watch_ibus_signal (self->ibus, TRUE);
  g_signal_connect (self->ibus, "global-engine-changed",
                    G_CALLBACK (on_global_engine_changed), self);

  ibus_manager_queue_spawn (self, NULL);
}

/**
 * shell_ibus_manager_get_default:
 *
 * Returns: (transfer none): the IBus manager
 */
ShellIBusManager *
shell_ibus_manager_get_default (void)
{
  static ShellIBusManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_IBUS_MANAGER, NULL);

  return instance;
}

/* ---------------------------------------------------------------------- */
/* ShellInputSource                                                       */

struct _ShellInputSource
{
  GObject parent_instance;

  char *type;
  char *id;
  char *display_name;
  char *short_name;
  int index;
  char *xkb_id;
  IBusPropList *properties;
  gboolean locked;
};

G_DEFINE_FINAL_TYPE (ShellInputSource, shell_input_source, G_TYPE_OBJECT)

enum
{
  PROP_SOURCE_0,
  PROP_SOURCE_ID,
  PROP_SHORT_NAME,
  PROP_INDEX,
  N_SOURCE_PROPS
};
static GParamSpec *source_props[N_SOURCE_PROPS];

enum { SOURCE_ACTIVATE, N_SOURCE_SIGNALS };
static guint source_signals[N_SOURCE_SIGNALS];

static ShellInputSource *
input_source_new (const char *type,
                  const char *id,
                  const char *display_name,
                  const char *short_name,
                  int         index)
{
  ShellInputSource *self = g_object_new (SHELL_TYPE_INPUT_SOURCE, NULL);
  IBusEngineDesc *desc;

  self->type = g_strdup (type);
  self->id = g_strdup (id);
  self->display_name = g_strdup (display_name);
  self->short_name = g_strdup (short_name);
  self->index = index;

  desc = ibus_manager_get_engine_desc (shell_ibus_manager_get_default (), id);
  if (!desc)
    {
      self->xkb_id = g_strdup (id);
    }
  else
    {
      const char *variant = ibus_engine_desc_get_layout_variant (desc);

      if (variant && *variant)
        self->xkb_id = g_strdup_printf ("%s+%s", ibus_engine_desc_get_layout (desc), variant);
      else
        self->xkb_id = g_strdup (ibus_engine_desc_get_layout (desc));
    }

  return self;
}

static void
input_source_set_short_name (ShellInputSource *self,
                             const char       *short_name)
{
  g_free (self->short_name);
  self->short_name = g_strdup (short_name);
  g_object_notify_by_pspec (G_OBJECT (self), source_props[PROP_SHORT_NAME]);
}

static void
input_source_set_properties (ShellInputSource *self,
                             IBusPropList     *properties)
{
  g_set_object (&self->properties, properties);
}

/**
 * shell_input_source_get_source_type:
 * @self: a #ShellInputSource
 *
 * Returns: "xkb", "ibus", or "external" for a keymap set by someone else
 */
const char *
shell_input_source_get_source_type (ShellInputSource *self)
{
  return self->type;
}

const char *
shell_input_source_get_id (ShellInputSource *self)
{
  return self->id;
}

const char *
shell_input_source_get_display_name (ShellInputSource *self)
{
  return self->display_name;
}

/**
 * shell_input_source_get_xkb_id:
 * @self: a #ShellInputSource
 *
 * Returns: the XKB layout ("layout" or "layout+variant") the source types with
 */
const char *
shell_input_source_get_xkb_id (ShellInputSource *self)
{
  return self->xkb_id;
}

/**
 * shell_input_source_get_properties:
 * @self: a #ShellInputSource
 *
 * Returns: (transfer none) (nullable): the IBus engine's properties
 */
IBusPropList *
shell_input_source_get_properties (ShellInputSource *self)
{
  return self->properties;
}

/**
 * shell_input_source_activate:
 * @self: a #ShellInputSource
 * @interactive: whether the user picked it
 */
void
shell_input_source_activate (ShellInputSource *self,
                             gboolean          interactive)
{
  g_return_if_fail (SHELL_IS_INPUT_SOURCE (self));

  g_signal_emit (self, source_signals[SOURCE_ACTIVATE], 0, interactive);
}

static void
shell_input_source_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellInputSource *self = SHELL_INPUT_SOURCE (object);

  switch (prop_id)
    {
    case PROP_SOURCE_ID:
      g_value_set_string (value, self->id);
      break;
    case PROP_SHORT_NAME:
      g_value_set_string (value, self->short_name);
      break;
    case PROP_INDEX:
      g_value_set_int (value, self->index);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_input_source_finalize (GObject *object)
{
  ShellInputSource *self = SHELL_INPUT_SOURCE (object);

  g_free (self->type);
  g_free (self->id);
  g_free (self->display_name);
  g_free (self->short_name);
  g_free (self->xkb_id);
  g_clear_object (&self->properties);

  G_OBJECT_CLASS (shell_input_source_parent_class)->finalize (object);
}

static void
shell_input_source_class_init (ShellInputSourceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags flags = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY;

  object_class->get_property = shell_input_source_get_property;
  object_class->finalize = shell_input_source_finalize;

  source_props[PROP_SOURCE_ID] = g_param_spec_string ("id", NULL, NULL, NULL, flags);
  source_props[PROP_SHORT_NAME] = g_param_spec_string ("short-name", NULL, NULL, NULL, flags);
  source_props[PROP_INDEX] = g_param_spec_int ("index", NULL, NULL, -1, G_MAXINT, -1, flags);
  g_object_class_install_properties (object_class, N_SOURCE_PROPS, source_props);

  /**
   * ShellInputSource::activate:
   * @self: the #ShellInputSource
   * @interactive: whether the user picked it
   */
  source_signals[SOURCE_ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_input_source_init (ShellInputSource *self)
{
  self->index = -1;
}

/* ---------------------------------------------------------------------- */
/* Input source settings: the session's, or the system's on the greeter   */

typedef struct
{
  char *type;
  char *id;
} SourceSetting;

static void
source_setting_free (SourceSetting *setting)
{
  g_free (setting->type);
  g_free (setting->id);
  g_free (setting);
}

#define SHELL_TYPE_INPUT_SOURCE_SETTINGS (input_source_settings_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputSourceSettings, input_source_settings,
                      SHELL, INPUT_SOURCE_SETTINGS, GObject)

struct _ShellInputSourceSettings
{
  GObject parent_instance;

  /* The session's settings, or NULL for the system's (from localed). */
  GSettings *settings;

  GDBusConnection *system_bus;
  guint localed_subscription;
  char *layouts, *variants, *options, *model;
};

G_DEFINE_FINAL_TYPE (ShellInputSourceSettings, input_source_settings, G_TYPE_OBJECT)

enum
{
  INPUT_SOURCES_CHANGED,
  KEYBOARD_OPTIONS_CHANGED,
  KEYBOARD_MODEL_CHANGED,
  PER_WINDOW_CHANGED,
  N_SETTINGS_SIGNALS
};
static guint settings_signals[N_SETTINGS_SIGNALS];

static GPtrArray *
settings_get_sources_list (ShellInputSourceSettings *self,
                           const char               *key)
{
  GPtrArray *list = g_ptr_array_new_with_free_func ((GDestroyNotify) source_setting_free);

  if (self->settings)
    {
      g_autoptr (GVariant) sources = g_settings_get_value (self->settings, key);
      GVariantIter iter;
      const char *type, *id;

      g_variant_iter_init (&iter, sources);
      while (g_variant_iter_next (&iter, "(&s&s)", &type, &id))
        {
          SourceSetting *setting = g_new0 (SourceSetting, 1);

          setting->type = g_strdup (type);
          setting->id = g_strdup (id);
          g_ptr_array_add (list, setting);
        }
    }
  else if (g_strcmp0 (key, "sources") == 0)
    {
      g_auto (GStrv) layouts = g_strsplit (self->layouts ? self->layouts : "", ",", -1);
      g_auto (GStrv) variants = g_strsplit (self->variants ? self->variants : "", ",", -1);
      guint n_variants = g_strv_length (variants);

      for (guint i = 0; layouts[i] && *layouts[i]; i++)
        {
          SourceSetting *setting = g_new0 (SourceSetting, 1);

          setting->type = g_strdup (SHELL_INPUT_SOURCE_TYPE_XKB);
          if (i < n_variants && *variants[i])
            setting->id = g_strdup_printf ("%s+%s", layouts[i], variants[i]);
          else
            setting->id = g_strdup (layouts[i]);
          g_ptr_array_add (list, setting);
        }
    }

  return list;
}

static void
settings_set_mru_sources (ShellInputSourceSettings *self,
                          GPtrArray                *sources)
{
  GVariantBuilder builder;

  if (!self->settings)
    return;

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(ss)"));
  for (guint i = 0; i < sources->len; i++)
    {
      ShellInputSource *source = g_ptr_array_index (sources, i);

      g_variant_builder_add (&builder, "(ss)", source->type, source->id);
    }
  g_settings_set_value (self->settings, "mru-sources", g_variant_builder_end (&builder));
}

static GStrv
settings_get_keyboard_options (ShellInputSourceSettings *self)
{
  if (self->settings)
    return g_settings_get_strv (self->settings, "xkb-options");

  return g_strsplit (self->options ? self->options : "", ",", -1);
}

static char *
settings_get_keyboard_model (ShellInputSourceSettings *self)
{
  if (self->settings)
    return g_settings_get_string (self->settings, "xkb-model");

  return g_strdup (self->model ? self->model : "");
}

static gboolean
settings_get_per_window (ShellInputSourceSettings *self)
{
  return self->settings && g_settings_get_boolean (self->settings, "per-window");
}

static void
on_settings_changed (GSettings                *settings,
                     const char               *key,
                     ShellInputSourceSettings *self)
{
  if (g_strcmp0 (key, "sources") == 0)
    g_signal_emit (self, settings_signals[INPUT_SOURCES_CHANGED], 0);
  else if (g_strcmp0 (key, "xkb-options") == 0)
    g_signal_emit (self, settings_signals[KEYBOARD_OPTIONS_CHANGED], 0);
  else if (g_strcmp0 (key, "xkb-model") == 0)
    g_signal_emit (self, settings_signals[KEYBOARD_MODEL_CHANGED], 0);
  else if (g_strcmp0 (key, "per-window") == 0)
    g_signal_emit (self, settings_signals[PER_WINDOW_CHANGED], 0);
}

static char *
lookup_string (GVariant   *props,
               const char *name)
{
  g_autoptr (GVariant) value = g_variant_lookup_value (props, name, G_VARIANT_TYPE_STRING);

  return g_strdup (value ? g_variant_get_string (value, NULL) : "");
}

static void
on_localed_props (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (ShellInputSourceSettings) self = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) props = NULL;
  g_autofree char *layouts = NULL, *variants = NULL, *options = NULL, *model = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, NULL);
  if (!reply)
    {
      g_message ("Input sources: could not get properties from org.freedesktop.locale1");
      return;
    }

  props = g_variant_get_child_value (reply, 0);
  layouts = lookup_string (props, "X11Layout");
  variants = lookup_string (props, "X11Variant");
  options = lookup_string (props, "X11Options");
  model = lookup_string (props, "X11Model");

  if (g_strcmp0 (layouts, self->layouts) != 0 || g_strcmp0 (variants, self->variants) != 0)
    {
      g_free (self->layouts);
      g_free (self->variants);
      self->layouts = g_steal_pointer (&layouts);
      self->variants = g_steal_pointer (&variants);
      g_signal_emit (self, settings_signals[INPUT_SOURCES_CHANGED], 0);
    }
  if (g_strcmp0 (options, self->options) != 0)
    {
      g_free (self->options);
      self->options = g_steal_pointer (&options);
      g_signal_emit (self, settings_signals[KEYBOARD_OPTIONS_CHANGED], 0);
    }
  if (g_strcmp0 (model, self->model) != 0)
    {
      g_free (self->model);
      self->model = g_steal_pointer (&model);
      g_signal_emit (self, settings_signals[KEYBOARD_MODEL_CHANGED], 0);
    }
}

static void
settings_reload_localed (ShellInputSourceSettings *self)
{
  if (!self->system_bus)
    return;

  g_dbus_connection_call (self->system_bus, "org.freedesktop.locale1",
                          "/org/freedesktop/locale1", "org.freedesktop.DBus.Properties",
                          "GetAll", g_variant_new ("(s)", "org.freedesktop.locale1"),
                          G_VARIANT_TYPE ("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                          on_localed_props, g_object_ref (self));
}

static void
on_localed_changed (GDBusConnection *connection,
                    const char      *sender,
                    const char      *path,
                    const char      *iface,
                    const char      *signal,
                    GVariant        *parameters,
                    gpointer         user_data)
{
  settings_reload_localed (user_data);
}

static void
input_source_settings_dispose (GObject *object)
{
  ShellInputSourceSettings *self = SHELL_INPUT_SOURCE_SETTINGS (object);

  if (self->localed_subscription)
    g_dbus_connection_signal_unsubscribe (self->system_bus, self->localed_subscription);
  self->localed_subscription = 0;
  g_clear_object (&self->system_bus);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (input_source_settings_parent_class)->dispose (object);
}

static void
input_source_settings_finalize (GObject *object)
{
  ShellInputSourceSettings *self = SHELL_INPUT_SOURCE_SETTINGS (object);

  g_free (self->layouts);
  g_free (self->variants);
  g_free (self->options);
  g_free (self->model);

  G_OBJECT_CLASS (input_source_settings_parent_class)->finalize (object);
}

static void
input_source_settings_class_init (ShellInputSourceSettingsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->dispose = input_source_settings_dispose;
  object_class->finalize = input_source_settings_finalize;

  settings_signals[INPUT_SOURCES_CHANGED] =
    g_signal_new ("input-sources-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  settings_signals[KEYBOARD_OPTIONS_CHANGED] =
    g_signal_new ("keyboard-options-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  settings_signals[KEYBOARD_MODEL_CHANGED] =
    g_signal_new ("keyboard-model-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  settings_signals[PER_WINDOW_CHANGED] =
    g_signal_new ("per-window-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

static void
input_source_settings_init (ShellInputSourceSettings *self)
{
}

static ShellInputSourceSettings *
input_source_settings_new (gboolean system)
{
  ShellInputSourceSettings *self = g_object_new (SHELL_TYPE_INPUT_SOURCE_SETTINGS, NULL);

  if (!system)
    {
      self->settings = g_settings_new (INPUT_SOURCES_SCHEMA);
      g_signal_connect (self->settings, "changed", G_CALLBACK (on_settings_changed), self);
      return self;
    }

  self->layouts = g_strdup ("");
  self->variants = g_strdup ("");
  self->options = g_strdup ("");
  self->model = g_strdup ("");

  self->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  if (self->system_bus)
    self->localed_subscription =
      g_dbus_connection_signal_subscribe (self->system_bus, "org.freedesktop.locale1",
                                          "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                          "/org/freedesktop/locale1", NULL,
                                          G_DBUS_SIGNAL_FLAGS_NONE,
                                          on_localed_changed, self, NULL);
  settings_reload_localed (self);

  return self;
}

/* ---------------------------------------------------------------------- */
/* ShellInputSourceManager                                                */

/* What a window (or the overview) typed with, for per-window sources. */
typedef struct
{
  guint generation;
  ShellInputSource *current;
} PerWindowSource;

static void
per_window_source_free (PerWindowSource *data)
{
  g_clear_object (&data->current);
  g_free (data);
}

#define PER_WINDOW_KEY "shell-input-source"

struct _ShellInputSourceManager
{
  GObject parent_instance;

  GPtrArray *input_sources;   /* by index; ShellInputSource */
  GHashTable *ibus_sources;   /* IBus id -> ShellInputSource, not owned */
  guint generation;           /* bumped whenever input_sources is rebuilt */
  ShellInputSource *current_source;

  GPtrArray *mru_sources;     /* ShellInputSource */
  GPtrArray *mru_sources_backup;

  guint keybinding_action;
  guint keybinding_action_backward;
  ShellInputSourcePopup *switcher_popup;

  ShellInputSourceSettings *settings;
  ShellInputKeyboardManager *keyboard_manager;
  ShellIBusManager *ibus_manager;
  gboolean ibus_ready;

  gboolean sources_per_window;
  gulong focus_window_notify_id;
  gboolean overview_visible;
  PerWindowSource *overview_source;

  gboolean disable_ibus;
};

G_DEFINE_FINAL_TYPE (ShellInputSourceManager, shell_input_source_manager, G_TYPE_OBJECT)

enum
{
  SOURCES_CHANGED,
  CURRENT_SOURCE_CHANGED,
  MANAGER_KEYMAP_CHANGED,
  N_MANAGER_SIGNALS
};
static guint manager_signals[N_MANAGER_SIGNALS];

static void input_sources_changed (ShellInputSourceManager *self);

static void
input_source_manager_modifiers_switcher (ShellInputSourceManager *self)
{
  ShellInputSource *source;
  int next_index;

  if (self->input_sources->len == 0)
    return;

  source = self->current_source ? self->current_source
                                : g_ptr_array_index (self->input_sources, 0);

  next_index = source->index + 1;
  if (next_index >= (int) self->input_sources->len)
    next_index = 0;

  shell_input_source_activate (g_ptr_array_index (self->input_sources, next_index), TRUE);
}

static void
on_switcher_selected (ShellInputSourcePopup   *popup,
                      int                      index,
                      ShellInputSourceManager *self)
{
  GPtrArray *sources = g_object_get_data (G_OBJECT (popup), "sources");

  if (index >= 0 && (guint) index < sources->len)
    shell_input_source_activate (g_ptr_array_index (sources, index), TRUE);
}

static void
on_switcher_destroy (ShellInputSourceManager *self)
{
  self->switcher_popup = NULL;
}

static void
switch_input_source (MetaDisplay        *display,
                     MetaWindow         *window,
                     const ClutterEvent *event,
                     MetaKeyBinding     *binding,
                     gpointer            user_data)
{
  ShellInputSourceManager *self = user_data;
  g_autoptr (GStrvBuilder) short_builder = NULL;
  g_autoptr (GStrvBuilder) display_builder = NULL;
  g_auto (GStrv) short_names = NULL;
  g_auto (GStrv) display_names = NULL;
  GPtrArray *sources;

  if (keyboard_manager_is_locked (self->keyboard_manager))
    return;

  if (self->mru_sources->len < 2)
    return;

  /* A popup switcher can't be shown while a menu holds the grab, so fall
   * back on simple switching. */
  if (shell_global_get_action_mode (shell_global_get ()) == SHELL_ACTION_MODE_POPUP)
    {
      input_source_manager_modifiers_switcher (self);
      return;
    }

  sources = g_ptr_array_copy (self->mru_sources, (GCopyFunc) g_object_ref, NULL);
  g_ptr_array_set_free_func (sources, g_object_unref);

  short_builder = g_strv_builder_new ();
  display_builder = g_strv_builder_new ();
  for (guint i = 0; i < sources->len; i++)
    {
      ShellInputSource *source = g_ptr_array_index (sources, i);

      g_strv_builder_add (short_builder, source->short_name);
      g_strv_builder_add (display_builder, source->display_name);
    }
  short_names = g_strv_builder_end (short_builder);
  display_names = g_strv_builder_end (display_builder);

  self->switcher_popup = shell_input_source_popup_new ((const char * const *) short_names,
                                                       (const char * const *) display_names,
                                                       self->keybinding_action,
                                                       self->keybinding_action_backward);
  g_object_set_data_full (G_OBJECT (self->switcher_popup), "sources", sources,
                          (GDestroyNotify) g_ptr_array_unref);
  g_signal_connect_object (self->switcher_popup, "selected",
                           G_CALLBACK (on_switcher_selected), self, 0);
  g_signal_connect_object (self->switcher_popup, "destroy",
                           G_CALLBACK (on_switcher_destroy), self, G_CONNECT_SWAPPED);

  if (!shell_switcher_popup_show (SHELL_SWITCHER_POPUP (self->switcher_popup),
                                  meta_key_binding_is_reversed (binding),
                                  meta_key_binding_get_name (binding),
                                  meta_key_binding_get_mask (binding)))
    shell_switcher_popup_fade_and_destroy (SHELL_SWITCHER_POPUP (self->switcher_popup));
}

static void
on_keyboard_options_changed (ShellInputSourceManager *self)
{
  g_auto (GStrv) options = settings_get_keyboard_options (self->settings);

  keyboard_manager_set_keyboard_options (self->keyboard_manager, (const char * const *) options);
  keyboard_manager_reapply (self->keyboard_manager);
}

static void
on_keyboard_model_changed (ShellInputSourceManager *self)
{
  g_autofree char *model = settings_get_keyboard_model (self->settings);

  keyboard_manager_set_keyboard_model (self->keyboard_manager, model);
  keyboard_manager_reapply (self->keyboard_manager);
}

static void
on_keymap_changed (ShellInputSourceManager *self)
{
  g_signal_emit (self, manager_signals[MANAGER_KEYMAP_CHANGED], 0);
}

static void
update_mru_settings (ShellInputSourceManager *self)
{
  /* Without IBus we lack a full picture of the sources, and while IBus is
   * temporarily disabled the setting must not change. */
  if (!self->ibus_ready || self->disable_ibus)
    return;

  settings_set_mru_sources (self->settings, self->mru_sources);
}

static gpointer
get_current_window (ShellInputSourceManager *self)
{
  if (self->overview_visible)
    return NULL;

  return meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));
}

static PerWindowSource *
get_per_window_source (ShellInputSourceManager *self,
                       gboolean                *found)
{
  MetaWindow *window;
  PerWindowSource *data;

  *found = TRUE;

  if (self->overview_visible)
    {
      if (!self->overview_source)
        self->overview_source = g_new0 (PerWindowSource, 1);
      return self->overview_source;
    }

  window = get_current_window (self);
  if (!window)
    {
      *found = FALSE;
      return NULL;
    }

  data = g_object_get_data (G_OBJECT (window), PER_WINDOW_KEY);
  if (!data)
    {
      data = g_new0 (PerWindowSource, 1);
      g_object_set_data_full (G_OBJECT (window), PER_WINDOW_KEY, data,
                              (GDestroyNotify) per_window_source_free);
    }

  return data;
}

static void
change_per_window_source (ShellInputSourceManager *self)
{
  PerWindowSource *data;
  gboolean found;

  if (!self->sources_per_window)
    return;

  data = get_per_window_source (self, &found);
  if (!found)
    return;

  data->generation = self->generation;
  g_set_object (&data->current, self->current_source);
}

static void
current_input_source_changed (ShellInputSourceManager *self,
                              ShellInputSource        *new_source,
                              gboolean                 interactive)
{
  g_autoptr (ShellInputSource) old_source = g_steal_pointer (&self->current_source);

  self->current_source = g_object_ref (new_source);

  g_signal_emit (self, manager_signals[CURRENT_SOURCE_CHANGED], 0, old_source);

  g_ptr_array_remove (self->mru_sources, new_source);
  g_ptr_array_insert (self->mru_sources, 0, g_object_ref (new_source));

  /* Only user-initiated switches go into the backup MRU; activations
   * during reload must not affect the order restored later. */
  if (interactive && self->disable_ibus && self->mru_sources_backup)
    {
      for (guint i = 0; i < self->mru_sources_backup->len; )
        {
          ShellInputSource *s = g_ptr_array_index (self->mru_sources_backup, i);

          if (g_strcmp0 (s->type, new_source->type) == 0 && g_strcmp0 (s->id, new_source->id) == 0)
            g_ptr_array_remove_index (self->mru_sources_backup, i);
          else
            i++;
        }
      g_ptr_array_insert (self->mru_sources_backup, 0, g_object_ref (new_source));
    }

  change_per_window_source (self);
}

/**
 * shell_input_source_manager_activate_input_source:
 * @self: a #ShellInputSourceManager
 * @source: the source to type with
 * @interactive: whether the user picked it
 */
void
shell_input_source_manager_activate_input_source (ShellInputSourceManager *self,
                                                  ShellInputSource        *source,
                                                  gboolean                 interactive)
{
  g_autofree char *engine = NULL;

  g_return_if_fail (SHELL_IS_INPUT_SOURCE_MANAGER (self));
  g_return_if_fail (SHELL_IS_INPUT_SOURCE (source));

  keyboard_manager_apply (self->keyboard_manager, source->xkb_id);

  if (g_strcmp0 (source->type, SHELL_INPUT_SOURCE_TYPE_IBUS) == 0)
    {
      engine = g_strdup (source->id);
    }
  else
    {
      g_auto (GStrv) parts = g_strsplit (source->id, "+", 2);
      g_autoptr (GList) languages =
        gnome_xkb_info_get_languages_for_layout (get_xkb_info (), source->id);

      engine = g_strdup_printf ("xkb:%s:%s:%s", parts[0], parts[1] ? parts[1] : "",
                                languages ? (const char *) languages->data : "eng");
    }

  ibus_manager_set_engine (self->ibus_manager, engine);

  current_input_source_changed (self, source, interactive);

  if (interactive)
    update_mru_settings (self);
}

static void
on_source_activate (ShellInputSource        *source,
                    gboolean                 interactive,
                    ShellInputSourceManager *self)
{
  shell_input_source_manager_activate_input_source (self, source, interactive);
}

static gboolean
same_source (ShellInputSource *a,
             const char       *type,
             const char       *id)
{
  return g_strcmp0 (a->type, type) == 0 && g_strcmp0 (a->id, id) == 0;
}

static void
update_mru_sources (ShellInputSourceManager *self)
{
  g_autoptr (GPtrArray) sources = g_ptr_array_copy (self->input_sources,
                                                    (GCopyFunc) g_object_ref, NULL);
  g_autoptr (GPtrArray) xkb_ids = g_ptr_array_new ();
  GPtrArray *mru;

  g_ptr_array_set_free_func (sources, g_object_unref);

  for (guint i = 0; i < self->input_sources->len; i++)
    g_ptr_array_add (xkb_ids, ((ShellInputSource *) g_ptr_array_index (self->input_sources, i))->xkb_id);
  keyboard_manager_set_user_layouts (self->keyboard_manager, xkb_ids);

  if (!self->disable_ibus && self->mru_sources_backup)
    {
      g_ptr_array_unref (self->mru_sources);
      self->mru_sources = g_steal_pointer (&self->mru_sources_backup);
    }

  /* Initialize from settings when we have no MRU sources list */
  if (self->mru_sources->len == 0)
    {
      g_autoptr (GPtrArray) mru_settings = settings_get_sources_list (self->settings, "mru-sources");

      for (guint i = 0; i < mru_settings->len; i++)
        {
          SourceSetting *setting = g_ptr_array_index (mru_settings, i);

          for (guint j = 0; j < sources->len; j++)
            {
              ShellInputSource *source = g_ptr_array_index (sources, j);

              if (same_source (source, setting->type, setting->id))
                {
                  g_ptr_array_add (self->mru_sources, g_object_ref (source));
                  break;
                }
            }
        }
    }

  mru = g_ptr_array_new_with_free_func (g_object_unref);
  if (self->mru_sources->len > 1)
    {
      for (guint i = 0; i < self->mru_sources->len; i++)
        {
          ShellInputSource *old = g_ptr_array_index (self->mru_sources, i);

          for (guint j = 0; j < sources->len; j++)
            {
              ShellInputSource *source = g_ptr_array_index (sources, j);

              if (same_source (source, old->type, old->id))
                {
                  g_ptr_array_add (mru, g_ptr_array_steal_index (sources, j));
                  break;
                }
            }
        }
    }

  for (guint j = 0; j < sources->len; j++)
    g_ptr_array_add (mru, g_object_ref (g_ptr_array_index (sources, j)));

  g_ptr_array_unref (self->mru_sources);
  self->mru_sources = mru;
}

static char *
make_engine_short_name (IBusEngineDesc *desc)
{
  const char *symbol = ibus_engine_desc_get_symbol (desc);
  g_auto (GStrv) lang = NULL;
  size_t len;

  if (symbol && *symbol)
    return g_strdup (symbol);

  lang = g_strsplit (ibus_engine_desc_get_language (desc), "_", 2);
  len = lang[0] ? strlen (lang[0]) : 0;
  if (len == 2 || len == 3)
    return g_ascii_strdown (lang[0], -1);

  return g_strdup ("⌨"); /* keyboard glyph */
}

static void
input_sources_changed (ShellInputSourceManager *self)
{
  g_autoptr (GPtrArray) settings = settings_get_sources_list (self->settings, "sources");
  g_autoptr (GHashTable) by_short_name = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                                                (GDestroyNotify) g_ptr_array_unref);
  g_autoptr (GPtrArray) ibus_ids = g_ptr_array_new ();
  g_autoptr (GPtrArray) infos = g_ptr_array_new_with_free_func (g_object_unref);

  g_clear_object (&self->current_source);
  for (guint i = 0; i < self->input_sources->len; i++)
    g_signal_handlers_disconnect_by_func (g_ptr_array_index (self->input_sources, i),
                                          on_source_activate, self);
  g_ptr_array_set_size (self->input_sources, 0);
  g_hash_table_remove_all (self->ibus_sources);
  self->generation++;

  for (guint i = 0; i < settings->len; i++)
    {
      SourceSetting *setting = g_ptr_array_index (settings, i);
      g_autofree char *display_name = NULL;
      g_autofree char *short_name = NULL;
      gboolean exists = FALSE;

      if (g_strcmp0 (setting->type, SHELL_INPUT_SOURCE_TYPE_XKB) == 0)
        {
          const char *dn, *sn;

          exists = gnome_xkb_info_get_layout_info (get_xkb_info (), setting->id, &dn, &sn, NULL, NULL);
          if (exists)
            {
              display_name = g_strdup (dn);
              short_name = g_strdup (sn);
            }
        }
      else if (g_strcmp0 (setting->type, SHELL_INPUT_SOURCE_TYPE_IBUS) == 0)
        {
          IBusEngineDesc *desc;

          if (self->disable_ibus)
            continue;

          desc = ibus_manager_get_engine_desc (self->ibus_manager, setting->id);
          if (desc)
            {
              const char *language = ibus_get_language_name (ibus_engine_desc_get_language (desc));
              const char *long_name = ibus_engine_desc_get_longname (desc);
              const char *textdomain = ibus_engine_desc_get_textdomain (desc);

              if (textdomain && *textdomain)
                long_name = g_dgettext (textdomain, long_name);

              exists = TRUE;
              display_name = g_strdup_printf ("%s (%s)", language, long_name);
              short_name = make_engine_short_name (desc);
            }
        }

      if (exists)
        g_ptr_array_add (infos, input_source_new (setting->type, setting->id,
                                                  display_name, short_name, infos->len));
    }

  if (infos->len == 0)
    {
      const char *dn = NULL, *sn = NULL;

      gnome_xkb_info_get_layout_info (get_xkb_info (), DEFAULT_LAYOUT, &dn, &sn, NULL, NULL);
      g_ptr_array_add (infos, input_source_new (SHELL_INPUT_SOURCE_TYPE_XKB, DEFAULT_LAYOUT,
                                                dn, sn, 0));
    }

  for (guint i = 0; i < infos->len; i++)
    {
      ShellInputSource *source = g_ptr_array_index (infos, i);
      GPtrArray *same;

      g_signal_connect_object (source, "activate", G_CALLBACK (on_source_activate), self, 0);

      same = g_hash_table_lookup (by_short_name, source->short_name);
      if (!same)
        {
          same = g_ptr_array_new ();
          g_hash_table_insert (by_short_name, g_strdup (source->short_name), same);
        }
      g_ptr_array_add (same, source);

      g_ptr_array_add (self->input_sources, g_object_ref (source));

      if (g_strcmp0 (source->type, SHELL_INPUT_SOURCE_TYPE_IBUS) == 0)
        {
          g_hash_table_insert (self->ibus_sources, source->id, source);
          g_ptr_array_add (ibus_ids, source->id);
        }
    }

  /* Number sources that share a short name: "en₁", "en₂" */
  for (guint i = 0; i < self->input_sources->len; i++)
    {
      ShellInputSource *source = g_ptr_array_index (self->input_sources, i);
      GPtrArray *same = g_hash_table_lookup (by_short_name, source->short_name);
      guint sub;

      if (!same || same->len < 2 || !g_ptr_array_find (same, source, &sub))
        continue;

      {
        g_autofree char *name = NULL;
        char subscript[8];
        int len = g_unichar_to_utf8 (0x2080 + sub + 1, subscript);

        subscript[len] = '\0';
        name = g_strconcat (source->short_name, subscript, NULL);
        input_source_set_short_name (source, name);
      }
    }

  g_signal_emit (self, manager_signals[SOURCES_CHANGED], 0);

  update_mru_sources (self);

  if (self->mru_sources->len > 0)
    shell_input_source_activate (g_ptr_array_index (self->mru_sources, 0), FALSE);

  /* All IBus engines are preloaded to make switching to them quicker. */
  ibus_manager_preload_engines (self->ibus_manager, ibus_ids);
}

/**
 * shell_input_source_manager_reload:
 * @self: a #ShellInputSourceManager
 *
 * Reads the input sources and keyboard options again.
 */
void
shell_input_source_manager_reload (ShellInputSourceManager *self)
{
  g_auto (GStrv) options = NULL;
  g_autofree char *model = NULL;

  g_return_if_fail (SHELL_IS_INPUT_SOURCE_MANAGER (self));

  options = settings_get_keyboard_options (self->settings);
  model = settings_get_keyboard_model (self->settings);
  keyboard_manager_set_keyboard_options (self->keyboard_manager, (const char * const *) options);
  keyboard_manager_set_keyboard_model (self->keyboard_manager, model);
  input_sources_changed (self);
}

static void
on_ibus_ready (ShellIBusManager        *manager,
               gboolean                 ready,
               ShellInputSourceManager *self)
{
  if (self->ibus_ready == ready)
    return;

  self->ibus_ready = ready;
  g_ptr_array_set_size (self->mru_sources, 0);
  input_sources_changed (self);
}

static gboolean
update_sub_property (IBusPropList *props,
                     IBusProperty *prop)
{
  IBusProperty *p;

  if (!props)
    return FALSE;

  for (guint i = 0; (p = ibus_prop_list_get (props, i)); i++)
    {
      if (g_strcmp0 (ibus_property_get_key (p), ibus_property_get_key (prop)) == 0 &&
          ibus_property_get_prop_type (p) == ibus_property_get_prop_type (prop))
        {
          ibus_property_update (p, prop);
          return TRUE;
        }
      else if (ibus_property_get_prop_type (p) == PROP_TYPE_MENU)
        {
          if (update_sub_property (ibus_property_get_sub_props (p), prop))
            return TRUE;
        }
    }

  return FALSE;
}

static void
on_properties_registered (ShellIBusManager        *manager,
                          const char              *engine_name,
                          IBusPropList            *props,
                          ShellInputSourceManager *self)
{
  ShellInputSource *source = engine_name ? g_hash_table_lookup (self->ibus_sources, engine_name) : NULL;

  if (!source)
    return;

  input_source_set_properties (source, props);

  if (source == self->current_source)
    g_signal_emit (self, manager_signals[CURRENT_SOURCE_CHANGED], 0, NULL);
}

static void
on_property_updated (ShellIBusManager        *manager,
                     const char              *engine_name,
                     IBusProperty            *prop,
                     ShellInputSourceManager *self)
{
  ShellInputSource *source = engine_name ? g_hash_table_lookup (self->ibus_sources, engine_name) : NULL;

  if (!source)
    return;

  if (update_sub_property (source->properties, prop) && source == self->current_source)
    g_signal_emit (self, manager_signals[CURRENT_SOURCE_CHANGED], 0, NULL);
}

static void
on_content_type (ShellIBusManager        *manager,
                 guint                    purpose,
                 guint                    hints,
                 ShellInputSourceManager *self)
{
  /* Avoid purpose changes while the switcher popup is shown, likely due to
   * the focus change the popup causes. */
  if (self->switcher_popup)
    return;

  if (purpose == IBUS_INPUT_PURPOSE_PASSWORD)
    {
      if (self->input_sources->len == g_hash_table_size (self->ibus_sources))
        return;

      if (self->disable_ibus)
        return;

      self->disable_ibus = TRUE;
      g_clear_pointer (&self->mru_sources_backup, g_ptr_array_unref);
      self->mru_sources_backup = g_ptr_array_copy (self->mru_sources, (GCopyFunc) g_object_ref, NULL);
      g_ptr_array_set_free_func (self->mru_sources_backup, g_object_unref);
    }
  else
    {
      if (!self->disable_ibus)
        return;

      self->disable_ibus = FALSE;
    }

  shell_input_source_manager_reload (self);
}

static ShellInputSource *
get_new_input_source (ShellInputSourceManager *self,
                      ShellInputSource        *current)
{
  if (self->input_sources->len == 0)
    return NULL;

  if (current)
    {
      for (guint i = 0; i < self->input_sources->len; i++)
        {
          ShellInputSource *source = g_ptr_array_index (self->input_sources, i);

          if (same_source (source, current->type, current->id))
            return source;
        }
    }

  return g_ptr_array_index (self->input_sources, 0);
}

static void
set_per_window_input_source (ShellInputSourceManager *self)
{
  PerWindowSource *data;
  gboolean found;

  data = get_per_window_source (self, &found);
  if (!found)
    return;

  if (data->generation != self->generation || !data->current)
    {
      ShellInputSource *source = get_new_input_source (self, data->current);

      data->generation = self->generation;
      g_set_object (&data->current, source);
    }

  if (data->current)
    shell_input_source_activate (data->current, FALSE);
}

static void
clear_per_window_sources (ShellInputSourceManager *self)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    g_object_set_data (G_OBJECT (meta_window_actor_get_meta_window (l->data)), PER_WINDOW_KEY, NULL);

  g_clear_pointer (&self->overview_source, per_window_source_free);
}

static void
on_per_window_changed (ShellInputSourceManager *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  self->sources_per_window = settings_get_per_window (self->settings);

  if (self->sources_per_window && !self->focus_window_notify_id)
    {
      self->focus_window_notify_id =
        g_signal_connect_swapped (display, "notify::focus-window",
                                  G_CALLBACK (set_per_window_input_source), self);
    }
  else if (!self->sources_per_window && self->focus_window_notify_id)
    {
      g_clear_signal_handler (&self->focus_window_notify_id, display);
      clear_per_window_sources (self);
    }
}

/**
 * shell_input_source_manager_set_overview_visible:
 * @self: a #ShellInputSourceManager
 * @visible: whether the overview is shown
 *
 * With per-window sources, the overview keeps its own source.
 */
void
shell_input_source_manager_set_overview_visible (ShellInputSourceManager *self,
                                                 gboolean                 visible)
{
  g_return_if_fail (SHELL_IS_INPUT_SOURCE_MANAGER (self));

  if (self->overview_visible == visible)
    return;

  self->overview_visible = visible;

  if (self->sources_per_window)
    set_per_window_input_source (self);
}

/**
 * shell_input_source_manager_get_current_source:
 * @self: a #ShellInputSourceManager
 *
 * Returns: (transfer none) (nullable): the source being typed with
 */
ShellInputSource *
shell_input_source_manager_get_current_source (ShellInputSourceManager *self)
{
  g_return_val_if_fail (SHELL_IS_INPUT_SOURCE_MANAGER (self), NULL);

  return self->current_source;
}

/**
 * shell_input_source_manager_get_input_sources:
 * @self: a #ShellInputSourceManager
 *
 * Returns: (transfer container) (element-type ShellInputSource): the sources,
 *   in their configured order
 */
GList *
shell_input_source_manager_get_input_sources (ShellInputSourceManager *self)
{
  GList *list = NULL;

  g_return_val_if_fail (SHELL_IS_INPUT_SOURCE_MANAGER (self), NULL);

  for (int i = self->input_sources->len - 1; i >= 0; i--)
    list = g_list_prepend (list, g_ptr_array_index (self->input_sources, i));

  return list;
}

static void
shell_input_source_manager_class_init (ShellInputSourceManagerClass *klass)
{
  GType type = G_TYPE_FROM_CLASS (klass);

  manager_signals[SOURCES_CHANGED] =
    g_signal_new ("sources-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  /**
   * ShellInputSourceManager::current-source-changed:
   * @self: the #ShellInputSourceManager
   * @old_source: (nullable): the source typed with before, if it changed
   */
  manager_signals[CURRENT_SOURCE_CHANGED] =
    g_signal_new ("current-source-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_INPUT_SOURCE);
  manager_signals[MANAGER_KEYMAP_CHANGED] =
    g_signal_new ("keymap-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

static void
shell_input_source_manager_init (ShellInputSourceManager *self)
{
  ShellGlobal *global = shell_global_get ();
  ShellWindowManager *wm = shell_window_manager_get_default ();
  g_autoptr (GSettings) wm_keybindings = g_settings_new (WM_KEYBINDINGS_SCHEMA);
  gboolean is_greeter;

  self->input_sources = g_ptr_array_new_with_free_func (g_object_unref);
  self->ibus_sources = g_hash_table_new (g_str_hash, g_str_equal);
  self->mru_sources = g_ptr_array_new_with_free_func (g_object_unref);

  self->keybinding_action =
    shell_window_manager_add_keybinding (wm, "switch-input-source", wm_keybindings,
                             META_KEY_BINDING_NONE, SHELL_ACTION_MODE_ALL,
                             switch_input_source, self, NULL);
  self->keybinding_action_backward =
    shell_window_manager_add_keybinding (wm, "switch-input-source-backward", wm_keybindings,
                             META_KEY_BINDING_IS_REVERSED, SHELL_ACTION_MODE_ALL,
                             switch_input_source, self, NULL);

  is_greeter = shell_session_mode_get_is_greeter (shell_session_mode_get_default ());
  self->settings = input_source_settings_new (is_greeter);
  g_signal_connect_swapped (self->settings, "input-sources-changed",
                            G_CALLBACK (input_sources_changed), self);
  g_signal_connect_swapped (self->settings, "keyboard-options-changed",
                            G_CALLBACK (on_keyboard_options_changed), self);
  g_signal_connect_swapped (self->settings, "keyboard-model-changed",
                            G_CALLBACK (on_keyboard_model_changed), self);

  self->keyboard_manager = keyboard_manager_get_default ();
  g_signal_connect_object (self->keyboard_manager, "keymap-changed",
                           G_CALLBACK (on_keymap_changed), self, G_CONNECT_SWAPPED);

  self->ibus_manager = shell_ibus_manager_get_default ();
  g_signal_connect_object (self->ibus_manager, "ready", G_CALLBACK (on_ibus_ready), self, 0);
  g_signal_connect_object (self->ibus_manager, "properties-registered",
                           G_CALLBACK (on_properties_registered), self, 0);
  g_signal_connect_object (self->ibus_manager, "property-updated",
                           G_CALLBACK (on_property_updated), self, 0);
  g_signal_connect_object (self->ibus_manager, "set-content-type",
                           G_CALLBACK (on_content_type), self, 0);

  g_signal_connect_object (shell_global_get_display (global), "modifiers-accelerator-activated",
                           G_CALLBACK (input_source_manager_modifiers_switcher), self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_swapped (self->settings, "per-window-changed",
                            G_CALLBACK (on_per_window_changed), self);
  on_per_window_changed (self);
}

/**
 * shell_input_source_manager_get_default:
 *
 * Returns: (transfer none): the input source manager
 */
ShellInputSourceManager *
shell_input_source_manager_get_default (void)
{
  static ShellInputSourceManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_INPUT_SOURCE_MANAGER, NULL);

  return instance;
}

/* ---------------------------------------------------------------------- */
/* The indicator in the top bar                                           */

#define SHELL_TYPE_INDICATOR_CONTAINER (indicator_container_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputIndicatorContainer, indicator_container, SHELL, INDICATOR_CONTAINER, StWidget)

struct _ShellInputIndicatorContainer
{
  StWidget parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellInputIndicatorContainer, indicator_container, ST_TYPE_WIDGET)

/* All children are measured, though only one is shown, so the indicator
 * keeps its size when the source changes. */
static void
indicator_container_get_preferred_width (ClutterActor *actor,
                                         float         for_height,
                                         float        *min_width,
                                         float        *nat_width)
{
  ClutterActor *child;

  *min_width = *nat_width = 0;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      float min, nat;

      clutter_actor_get_preferred_width (child, for_height, &min, &nat);
      *min_width = MAX (*min_width, min);
      *nat_width = MAX (*nat_width, nat);
    }
}

static void
indicator_container_get_preferred_height (ClutterActor *actor,
                                          float         for_width,
                                          float        *min_height,
                                          float        *nat_height)
{
  ClutterActor *child;

  *min_height = *nat_height = 0;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      float min, nat;

      clutter_actor_get_preferred_height (child, for_width, &min, &nat);
      *min_height = MAX (*min_height, min);
      *nat_height = MAX (*nat_height, nat);
    }
}

static void
indicator_container_allocate (ClutterActor          *actor,
                              const ClutterActorBox *box)
{
  ClutterActorBox child_box = { 0, 0, clutter_actor_box_get_width (box),
                                clutter_actor_box_get_height (box) };
  ClutterActor *child;

  clutter_actor_set_allocation (actor, box);

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    clutter_actor_allocate_align_fill (child, &child_box, 0.5, 0.5, FALSE, FALSE);
}

static void
indicator_container_class_init (ShellInputIndicatorContainerClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->get_preferred_width = indicator_container_get_preferred_width;
  actor_class->get_preferred_height = indicator_container_get_preferred_height;
  actor_class->allocate = indicator_container_allocate;
}

static void
indicator_container_init (ShellInputIndicatorContainer *self)
{
}

struct _ShellInputSourceIndicator
{
  ShellPanelButton parent_instance;

  ShellInputSourceManager *manager;
  ClutterActor *container;
  ShellPopupBaseMenuItem *prop_separator;
  ShellPopupMenuSection *prop_section;
  ShellPopupMenuItem *show_layout_item;

  GPtrArray *input_sources;    /* ShellInputSource, as shown */
  GHashTable *menu_items;      /* indicator index -> ShellPopupBaseMenuItem */
  GHashTable *indicator_labels;/* indicator index -> StLabel */
};

G_DEFINE_FINAL_TYPE (ShellInputSourceIndicator, shell_input_source_indicator, SHELL_TYPE_PANEL_BUTTON)

static ShellPopupMenuBase *
indicator_menu (ShellInputSourceIndicator *self)
{
  return shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self));
}

static ShellInputSource *
create_external_source (ShellInputSourceIndicator *self)
{
  ClutterKeymap *keymap = default_keymap ();
  ShellInputSource *source = input_source_new ("external", "external",
                                               clutter_keymap_get_current_display_name (keymap),
                                               clutter_keymap_get_current_short_name (keymap),
                                               -1);

  source->locked = keyboard_manager_is_locked (keyboard_manager_get_default ());
  return source;
}

static ShellInputSource *
indicator_get_current_source (ShellInputSourceIndicator *self)
{
  if (keyboard_manager_is_external (keyboard_manager_get_default ()))
    return self->input_sources->len > 0 ? g_ptr_array_index (self->input_sources, 0) : NULL;

  return self->manager->current_source;
}

static int
indicator_index (ShellInputSourceIndicator *self,
                 ShellInputSource          *source)
{
  return (keyboard_manager_is_external (keyboard_manager_get_default ()) ? 1 : 0) + source->index;
}

static void
indicator_update_input_sources (ShellInputSourceIndicator *self)
{
  ShellInputKeyboardManager *keyboard_manager = keyboard_manager_get_default ();

  g_ptr_array_set_size (self->input_sources, 0);

  if (keyboard_manager_is_locked (keyboard_manager))
    {
      g_ptr_array_add (self->input_sources, create_external_source (self));
      return;
    }

  if (keyboard_manager_is_external (keyboard_manager))
    g_ptr_array_add (self->input_sources, create_external_source (self));

  for (guint i = 0; i < self->manager->input_sources->len; i++)
    g_ptr_array_add (self->input_sources,
                     g_object_ref (g_ptr_array_index (self->manager->input_sources, i)));
}

static void
on_layout_item_activate (ShellPopupBaseMenuItem *item,
                         ShellPopupBaseMenuItem *activated,
                         ShellInputSource       *source)
{
  shell_input_source_activate (source, TRUE);
}

static void
on_source_short_name (ShellInputSource *source,
                      GParamSpec       *pspec,
                      ClutterActor     *item)
{
  StLabel *indicator = g_object_get_data (G_OBJECT (item), "indicator");
  StLabel *label = g_object_get_data (G_OBJECT (item), "panel-label");

  st_label_set_text (indicator, source->short_name);
  st_label_set_text (label, source->short_name);
}

static ShellPopupBaseMenuItem *
layout_menu_item_new (ShellInputSource *source)
{
  ShellPopupBaseMenuItem *item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM, NULL);
  ClutterActor *label, *indicator;

  label = g_object_new (ST_TYPE_LABEL, "text", source->display_name, "x-expand", TRUE, NULL);
  indicator = g_object_new (ST_TYPE_LABEL, "text", source->short_name, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (item), label);
  clutter_actor_add_child (CLUTTER_ACTOR (item), indicator);
  st_widget_set_label_actor (ST_WIDGET (item), label);
  g_object_set_data (G_OBJECT (item), "indicator", indicator);

  return item;
}

static void
indicator_add_source_indicators (ShellInputSourceIndicator *self)
{
  for (guint i = 0; i < self->input_sources->len; i++)
    {
      ShellInputSource *source = g_ptr_array_index (self->input_sources, i);
      ShellPopupBaseMenuItem *item = layout_menu_item_new (source);
      ClutterActor *label;
      int index;

      if (g_strcmp0 (source->type, "external") != 0)
        g_signal_connect_object (item, "activate", G_CALLBACK (on_layout_item_activate), source, 0);
      else
        shell_popup_base_menu_item_set_sensitive (item, FALSE);

      shell_popup_base_menu_item_set_ornament (item, source->locked ? SHELL_POPUP_ORNAMENT_HIDDEN
                                                                    : SHELL_POPUP_ORNAMENT_NO_DOT);

      label = g_object_new (ST_TYPE_LABEL, "text", source->short_name, "visible", FALSE, NULL);
      g_object_set_data (G_OBJECT (item), "panel-label", label);

      index = indicator_index (self, source);
      g_hash_table_insert (self->menu_items, GINT_TO_POINTER (index), item);
      g_hash_table_insert (self->indicator_labels, GINT_TO_POINTER (index), label);
      g_signal_connect_object (source, "notify::short-name",
                               G_CALLBACK (on_source_short_name), item, 0);

      shell_popup_menu_base_add_menu_item (indicator_menu (self), G_OBJECT (item), index);
      clutter_actor_add_child (self->container, label);
    }
}

static void
destroy_actor_value (gpointer key,
                     gpointer value,
                     gpointer user_data)
{
  clutter_actor_destroy (value);
}

static void
indicator_sources_changed (ShellInputSourceIndicator *self)
{
  indicator_update_input_sources (self);

  g_hash_table_foreach (self->menu_items, destroy_actor_value, NULL);
  g_hash_table_foreach (self->indicator_labels, destroy_actor_value, NULL);
  g_hash_table_remove_all (self->menu_items);
  g_hash_table_remove_all (self->indicator_labels);

  indicator_add_source_indicators (self);
}

static void
indicator_set_source_active (ShellInputSourceIndicator *self,
                             ShellInputSource          *source,
                             gboolean                   active)
{
  gpointer index;
  ShellPopupBaseMenuItem *item;
  ClutterActor *label;

  if (!source)
    return;

  index = GINT_TO_POINTER (indicator_index (self, source));
  item = g_hash_table_lookup (self->menu_items, index);
  label = g_hash_table_lookup (self->indicator_labels, index);

  if (!source->locked && item)
    shell_popup_base_menu_item_set_ornament (item, active ? SHELL_POPUP_ORNAMENT_DOT
                                                          : SHELL_POPUP_ORNAMENT_NO_DOT);
  if (label)
    shell_actor_set_visible (label, active);
}

static int
count_grapheme_clusters (const char *text)
{
  int n_attrs, count = 0;
  g_autofree PangoLogAttr *attrs = NULL;
  int len = g_utf8_strlen (text, -1);

  n_attrs = len + 1;
  attrs = g_new0 (PangoLogAttr, n_attrs);
  pango_get_log_attrs (text, -1, -1, pango_language_get_default (), attrs, n_attrs);

  for (int i = 0; i < len; i++)
    {
      if (attrs[i].is_cursor_position)
        count++;
    }

  return count;
}

typedef struct
{
  IBusProperty *prop;
  GPtrArray *radio_group;    /* ShellPopupBaseMenuItem, not owned */
} PropItem;

static void
prop_item_free (PropItem *data)
{
  g_clear_object (&data->prop);
  g_clear_pointer (&data->radio_group, g_ptr_array_unref);
  g_free (data);
}

static PropItem *
item_prop (gpointer item)
{
  return g_object_get_data (G_OBJECT (item), "ibus-prop");
}

static void
on_radio_activate (ShellPopupBaseMenuItem *item)
{
  ShellIBusManager *ibus_manager = shell_ibus_manager_get_default ();
  PropItem *data = item_prop (item);

  if (ibus_property_get_state (data->prop) == PROP_STATE_CHECKED)
    return;

  for (guint j = 0; j < data->radio_group->len; j++)
    {
      ShellPopupBaseMenuItem *other = g_ptr_array_index (data->radio_group, j);
      PropItem *other_data = item_prop (other);
      gboolean checked = other == item;

      shell_popup_base_menu_item_set_ornament (other, checked ? SHELL_POPUP_ORNAMENT_DOT
                                                              : SHELL_POPUP_ORNAMENT_NO_DOT);
      ibus_property_set_state (other_data->prop, checked ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED);
      ibus_manager_activate_property (ibus_manager, ibus_property_get_key (other_data->prop),
                                      checked ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED);
    }
}

static void
on_toggle_toggled (ShellPopupSwitchMenuItem *item)
{
  PropItem *data = item_prop (item);
  IBusPropState state = shell_popup_switch_menu_item_get_state (item) ? PROP_STATE_CHECKED
                                                                      : PROP_STATE_UNCHECKED;

  ibus_property_set_state (data->prop, state);
  ibus_manager_activate_property (shell_ibus_manager_get_default (),
                                  ibus_property_get_key (data->prop), state);
}

static void
on_normal_activate (ShellPopupBaseMenuItem *item)
{
  PropItem *data = item_prop (item);

  ibus_manager_activate_property (shell_ibus_manager_get_default (),
                                  ibus_property_get_key (data->prop),
                                  ibus_property_get_state (data->prop));
}

static void
attach_prop (gpointer      item,
             IBusProperty *prop,
             GPtrArray    *radio_group)
{
  PropItem *data = g_new0 (PropItem, 1);

  data->prop = g_object_ref (prop);
  data->radio_group = radio_group ? g_ptr_array_ref (radio_group) : NULL;
  g_object_set_data_full (G_OBJECT (item), "ibus-prop", data, (GDestroyNotify) prop_item_free);
}

static void
indicator_build_prop_sub_menu (ShellInputSourceIndicator *self,
                               ShellPopupMenuBase        *menu,
                               IBusPropList              *props)
{
  g_autoptr (GPtrArray) radio_group = NULL;
  IBusProperty *prop;

  if (!props)
    return;

  radio_group = g_ptr_array_new ();

  for (guint i = 0; (prop = ibus_prop_list_get (props, i)); i++)
    {
      gpointer item;
      IBusPropType type;

      if (!ibus_property_get_visible (prop))
        continue;

      if (g_strcmp0 (ibus_property_get_key (prop), "InputMode") == 0)
        {
          IBusText *symbol = ibus_property_get_symbol (prop);
          const char *text = symbol ? ibus_text_get_text (symbol)
                                    : ibus_text_get_text (ibus_property_get_label (prop));
          ShellInputSource *current = indicator_get_current_source (self);

          if (current && text)
            {
              StLabel *label = g_hash_table_lookup (self->indicator_labels,
                                                    GINT_TO_POINTER (indicator_index (self, current)));
              int n = count_grapheme_clusters (text);

              if (label && n > 0 && n < 3)
                st_label_set_text (label, text);
            }
        }

      type = ibus_property_get_prop_type (prop);
      switch (type)
        {
        case PROP_TYPE_MENU:
          item = shell_popup_sub_menu_menu_item_new (ibus_text_get_text (ibus_property_get_label (prop)),
                                                     FALSE);
          indicator_build_prop_sub_menu (self,
                                         SHELL_POPUP_MENU_BASE (shell_popup_sub_menu_menu_item_get_menu (item)),
                                         ibus_property_get_sub_props (prop));
          break;

        case PROP_TYPE_RADIO:
          item = shell_popup_menu_item_new (ibus_text_get_text (ibus_property_get_label (prop)));
          g_ptr_array_add (radio_group, item);
          attach_prop (item, prop, radio_group);
          shell_popup_base_menu_item_set_ornament (item,
                                                   ibus_property_get_state (prop) == PROP_STATE_CHECKED
                                                   ? SHELL_POPUP_ORNAMENT_DOT : SHELL_POPUP_ORNAMENT_NO_DOT);
          g_signal_connect (item, "activate", G_CALLBACK (on_radio_activate), NULL);
          break;

        case PROP_TYPE_TOGGLE:
          item = shell_popup_switch_menu_item_new (ibus_text_get_text (ibus_property_get_label (prop)),
                                                   ibus_property_get_state (prop) == PROP_STATE_CHECKED);
          attach_prop (item, prop, NULL);
          g_signal_connect (item, "toggled", G_CALLBACK (on_toggle_toggled), NULL);
          break;

        case PROP_TYPE_NORMAL:
          item = shell_popup_menu_item_new (ibus_text_get_text (ibus_property_get_label (prop)));
          attach_prop (item, prop, NULL);
          g_signal_connect (item, "activate", G_CALLBACK (on_normal_activate), NULL);
          break;

        case PROP_TYPE_SEPARATOR:
          item = shell_popup_separator_menu_item_new (NULL);
          break;

        default:
          g_message ("Input sources: IBus property %s has invalid type %d", ibus_property_get_key (prop), type);
          continue;
        }

      shell_popup_base_menu_item_set_sensitive (item, ibus_property_get_sensitive (prop));
      shell_popup_menu_base_add_menu_item (menu, G_OBJECT (item), -1);
    }
}

static void
indicator_build_prop_section (ShellInputSourceIndicator *self,
                              IBusPropList              *properties)
{
  ShellPopupMenuBase *section = SHELL_POPUP_MENU_BASE (self->prop_section);

  clutter_actor_hide (CLUTTER_ACTOR (self->prop_separator));
  clutter_actor_hide (shell_popup_menu_base_get_actor (section));
  shell_popup_menu_base_remove_all (section);

  indicator_build_prop_sub_menu (self, section, properties);

  if (!shell_popup_menu_base_is_empty (section))
    {
      clutter_actor_show (shell_popup_menu_base_get_actor (section));
      clutter_actor_show (CLUTTER_ACTOR (self->prop_separator));
    }
}

static void
on_current_source_changed (ShellInputSourceManager   *manager,
                           ShellInputSource          *old_source,
                           ShellInputSourceIndicator *self)
{
  ShellInputSource *new_source = indicator_get_current_source (self);

  if (old_source)
    indicator_set_source_active (self, old_source, FALSE);

  if (!new_source || (self->input_sources->len < 2 && !new_source->properties))
    {
      /* With no valid source, or a single one that isn't an IBus source
       * with properties, there is nothing to show. */
      shell_popup_menu_base_close (indicator_menu (self), SHELL_POPUP_ANIMATION_NONE);
      clutter_actor_hide (CLUTTER_ACTOR (self));
      return;
    }

  clutter_actor_show (CLUTTER_ACTOR (self));

  indicator_build_prop_section (self, new_source->properties);

  indicator_set_source_active (self, new_source, TRUE);
}

static void
on_indicator_keymap_changed (ShellInputSourceIndicator *self)
{
  indicator_sources_changed (self);
  indicator_set_source_active (self, indicator_get_current_source (self), TRUE);
}

static void
on_indicator_session_updated (ShellInputSourceIndicator *self)
{
  /* "allow-settings" also means "may pop up windows from shell menus". */
  shell_actor_set_visible (CLUTTER_ACTOR (self->show_layout_item),
                           shell_session_mode_get_allow_settings (shell_session_mode_get_default ()));
}

static void
show_layout (ClutterEvent *event,
             gpointer      user_data)
{
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                               "org.gnome.Tecla.desktop");

  shell_global_launching_from_menu (shell_global_get ());
  if (app)
    shell_app_activate (app);
}

static void
shell_input_source_indicator_dispose (GObject *object)
{
  ShellInputSourceIndicator *self = SHELL_INPUT_SOURCE_INDICATOR (object);

  if (self->manager)
    {
      g_signal_handlers_disconnect_by_data (self->manager, self);
      self->manager = NULL;
    }

  G_OBJECT_CLASS (shell_input_source_indicator_parent_class)->dispose (object);
}

static void
shell_input_source_indicator_finalize (GObject *object)
{
  ShellInputSourceIndicator *self = SHELL_INPUT_SOURCE_INDICATOR (object);

  g_ptr_array_unref (self->input_sources);
  g_hash_table_unref (self->menu_items);
  g_hash_table_unref (self->indicator_labels);

  G_OBJECT_CLASS (shell_input_source_indicator_parent_class)->finalize (object);
}

static void
shell_input_source_indicator_constructed (GObject *object)
{
  ShellInputSourceIndicator *self = SHELL_INPUT_SOURCE_INDICATOR (object);
  ShellPopupMenuBase *menu;

  G_OBJECT_CLASS (shell_input_source_indicator_parent_class)->constructed (object);

  menu = indicator_menu (self);

  self->container = g_object_new (SHELL_TYPE_INDICATOR_CONTAINER,
                                  "style-class", "system-status-icon",
                                  NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->container);

  self->prop_separator = SHELL_POPUP_BASE_MENU_ITEM (shell_popup_separator_menu_item_new (NULL));
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->prop_separator), -1);
  self->prop_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->prop_section), -1);
  clutter_actor_hide (shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self->prop_section)));

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  self->show_layout_item = shell_popup_menu_base_add_action (menu, _("Show Keyboard Layout"),
                                                             show_layout, NULL, NULL);
  shell_popup_menu_base_add_settings_action (menu, _("Keyboard Settings"),
                                             "nitronic-keyboard-panel.desktop");

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (on_indicator_session_updated), self, G_CONNECT_SWAPPED);
  on_indicator_session_updated (self);

  self->manager = shell_input_source_manager_get_default ();
  g_signal_connect_swapped (self->manager, "sources-changed",
                            G_CALLBACK (indicator_sources_changed), self);
  g_signal_connect (self->manager, "current-source-changed",
                    G_CALLBACK (on_current_source_changed), self);
  g_signal_connect_swapped (self->manager, "keymap-changed",
                            G_CALLBACK (on_indicator_keymap_changed), self);
  shell_input_source_manager_reload (self->manager);
}

static void
shell_input_source_indicator_class_init (ShellInputSourceIndicatorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_input_source_indicator_constructed;
  object_class->dispose = shell_input_source_indicator_dispose;
  object_class->finalize = shell_input_source_indicator_finalize;
}

static void
shell_input_source_indicator_init (ShellInputSourceIndicator *self)
{
  self->input_sources = g_ptr_array_new_with_free_func (g_object_unref);
  self->menu_items = g_hash_table_new (NULL, NULL);
  self->indicator_labels = g_hash_table_new (NULL, NULL);
}

/**
 * shell_input_source_indicator_new:
 *
 * Returns: (transfer floating): the keyboard layout indicator of the top bar
 */
ShellInputSourceIndicator *
shell_input_source_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_INPUT_SOURCE_INDICATOR,
                       "menu-alignment", 0.5f,
                       "accessible-name", _("Keyboard"),
                       NULL);
}
