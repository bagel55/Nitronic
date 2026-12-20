/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The on-screen help for drawing tablet pads: a diagram of the pad with
 * what each button, ring, strip and dial does, which can also reassign them.
 * Replaces js/ui/padOsd.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <gsettings-desktop-schemas/gdesktop-enums.h>
#include <librsvg/rsvg.h>
#include <clutter/clutter-pango.h>
#include <meta/display.h>
#include <meta/util.h>
#include <meta/meta-enums.h>

#include "shell-pad-osd.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-monitor-constraint.h"
#include "shell-popup-menu.h"
#include "shell-action-modes.h"
#include "shell-util.h"

#define PAD_OSD_BUS_NAME    "io.github.bagel55.Nitronic.Shell.Wacom.PadOsd"
#define PAD_OSD_OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/Wacom"

#define BUTTON_FEATURE (-1)

typedef enum
{
  ARRANGE_LTR,
  ARRANGE_RTL,
} Arrangement;

/* ---------------------------------------------------------------------- */
/* PadChooser: picks another pad of the same tablet                       */

#define PAD_TYPE_CHOOSER (pad_chooser_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadChooser, pad_chooser, PAD, CHOOSER, StButton)

struct _ShellPadChooser
{
  StButton parent_instance;

  ClutterInputDevice *current_device;
  ShellPopupMenu *menu;
  ShellPopupMenuManager *menu_manager;
};

G_DEFINE_FINAL_TYPE (ShellPadChooser, pad_chooser, ST_TYPE_BUTTON)

enum { PAD_SELECTED, N_CHOOSER_SIGNALS };
static guint chooser_signals[N_CHOOSER_SIGNALS];

static void
on_chooser_menu_closed (ShellPadChooser *self)
{
  st_button_set_checked (ST_BUTTON (self), FALSE);
}

typedef struct
{
  ShellPadChooser *chooser;
  ClutterInputDevice *device;
} PadChoice;

static void
pad_choice_free (gpointer data)
{
  PadChoice *choice = data;

  g_object_unref (choice->device);
  g_free (choice);
}

static void
on_pad_chosen (ClutterEvent *event,
               gpointer      user_data)
{
  PadChoice *choice = user_data;

  g_signal_emit (choice->chooser, chooser_signals[PAD_SELECTED], 0, choice->device);
}

static void
pad_chooser_clear_menu (ShellPadChooser *self)
{
  if (!self->menu)
    return;

  shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (self->menu));
  g_clear_object (&self->menu);
  g_clear_object (&self->menu_manager);
}

static void
pad_chooser_ensure_menu (ShellPadChooser *self,
                         GPtrArray       *devices)
{
  ClutterActor *menu_actor;

  self->menu = g_object_ref_sink (shell_popup_menu_new (CLUTTER_ACTOR (self), 0.5f, ST_SIDE_TOP));
  g_signal_connect_swapped (self->menu, "menu-closed",
                            G_CALLBACK (on_chooser_menu_closed), self);

  menu_actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self->menu));
  clutter_actor_hide (menu_actor);
  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), menu_actor);

  self->menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);
  shell_popup_menu_manager_add_menu (self->menu_manager, SHELL_POPUP_MENU_BASE (self->menu), -1);

  for (guint i = 0; i < devices->len; i++)
    {
      ClutterInputDevice *device = g_ptr_array_index (devices, i);
      PadChoice *choice;

      if (device == self->current_device)
        continue;

      choice = g_new0 (PadChoice, 1);
      choice->chooser = self;
      choice->device = g_object_ref (device);
      shell_popup_menu_base_add_action (SHELL_POPUP_MENU_BASE (self->menu),
                                        clutter_input_device_get_device_name (device),
                                        on_pad_chosen, choice, pad_choice_free);
    }
}

static void
pad_chooser_update (ShellPadChooser *self,
                    GPtrArray       *devices)
{
  pad_chooser_clear_menu (self);
  st_button_set_checked (ST_BUTTON (self), FALSE);
  pad_chooser_ensure_menu (self, devices);
}

static void
pad_chooser_clicked (StButton *button,
                     int       clicked_button)
{
  ShellPadChooser *self = PAD_CHOOSER (button);

  if (st_button_get_checked (button))
    {
      if (self->menu)
        shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);
      else
        st_button_set_checked (button, FALSE);
    }
  else if (self->menu)
    {
      shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);
    }
}

static void
pad_chooser_destroy (ClutterActor *actor)
{
  pad_chooser_clear_menu (PAD_CHOOSER (actor));

  CLUTTER_ACTOR_CLASS (pad_chooser_parent_class)->destroy (actor);
}

static void
pad_chooser_class_init (ShellPadChooserClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StButtonClass *button_class = ST_BUTTON_CLASS (klass);

  actor_class->destroy = pad_chooser_destroy;
  button_class->clicked = pad_chooser_clicked;

  chooser_signals[PAD_SELECTED] =
    g_signal_new ("pad-selected", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, CLUTTER_TYPE_INPUT_DEVICE);
}

static void
pad_chooser_init (ShellPadChooser *self)
{
}

static ShellPadChooser *
pad_chooser_new (ClutterInputDevice *device,
                 GPtrArray          *group_devices)
{
  ShellPadChooser *self = g_object_new (PAD_TYPE_CHOOSER,
                                   "style-class", "pad-chooser-button",
                                   "toggle-mode", TRUE,
                                   NULL);
  ClutterActor *arrow;

  self->current_device = device;

  arrow = g_object_new (ST_TYPE_ICON,
                        "style-class", "popup-menu-arrow",
                        "icon-name", "pan-down-symbolic",
                        "accessible-role", ATK_ROLE_ARROW,
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  st_bin_set_child (ST_BIN (self), arrow);
  pad_chooser_ensure_menu (self, group_devices);

  return self;
}

/* ---------------------------------------------------------------------- */
/* KeybindingEntry: records the next key combination pressed              */

#define PAD_TYPE_KEYBINDING_ENTRY (keybinding_entry_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadKeybindingEntry, keybinding_entry, PAD, KEYBINDING_ENTRY, StEntry)

struct _ShellPadKeybindingEntry
{
  StEntry parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellPadKeybindingEntry, keybinding_entry, ST_TYPE_ENTRY)

enum { KEYBINDING_EDITED, N_ENTRY_SIGNALS };
static guint entry_signals[N_ENTRY_SIGNALS];

static gboolean
keybinding_entry_captured_event (ClutterActor *actor,
                                 ClutterEvent *event)
{
  g_autofree char *str = NULL;

  if (clutter_event_type (event) != CLUTTER_KEY_PRESS)
    return CLUTTER_EVENT_PROPAGATE;

  str = meta_accelerator_name (clutter_event_get_state (event),
                               clutter_event_get_key_symbol (event));
  st_entry_set_text (ST_ENTRY (actor), str);
  g_signal_emit (actor, entry_signals[KEYBINDING_EDITED], 0, str);

  return CLUTTER_EVENT_STOP;
}

static void
keybinding_entry_class_init (ShellPadKeybindingEntryClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->captured_event = keybinding_entry_captured_event;

  entry_signals[KEYBINDING_EDITED] =
    g_signal_new ("keybinding-edited", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
keybinding_entry_init (ShellPadKeybindingEntry *self)
{
}

/* ---------------------------------------------------------------------- */
/* ActionComboBox: what a pad button does                                 */

#define PAD_TYPE_ACTION_COMBO_BOX (action_combo_box_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadActionComboBox, action_combo_box, PAD, ACTION_COMBO_BOX, StButton)

struct _ShellPadActionComboBox
{
  StButton parent_instance;

  StLabel *label;
  ShellPopupMenu *edit_menu;
  ShellPopupMenuManager *edit_menu_manager;
  GPtrArray *button_items;
};

G_DEFINE_FINAL_TYPE (ShellPadActionComboBox, action_combo_box, ST_TYPE_BUTTON)

enum { ACTION_SELECTED, N_COMBO_SIGNALS };
static guint combo_signals[N_COMBO_SIGNALS];

static const struct
{
  GDesktopPadButtonAction action;
  const char *label;
  gboolean button_only;
} action_labels[] = {
  { G_DESKTOP_PAD_BUTTON_ACTION_NONE, N_("App defined"), FALSE },
  { G_DESKTOP_PAD_BUTTON_ACTION_HELP, N_("Show on-screen help"), TRUE },
  { G_DESKTOP_PAD_BUTTON_ACTION_SWITCH_MONITOR, N_("Switch monitor"), TRUE },
  { G_DESKTOP_PAD_BUTTON_ACTION_KEYBINDING, N_("Assign keystroke"), FALSE },
};

static void
action_combo_box_set_action (ShellPadActionComboBox  *self,
                             GDesktopPadButtonAction action)
{
  for (guint i = 0; i < G_N_ELEMENTS (action_labels); i++)
    {
      if (action_labels[i].action == action)
        st_label_set_text (self->label, _(action_labels[i].label));
    }
}

static void
action_combo_box_popdown (ShellPadActionComboBox *self)
{
  shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self->edit_menu), SHELL_POPUP_ANIMATION_FULL);
}

typedef struct
{
  ShellPadActionComboBox *combo;
  GDesktopPadButtonAction action;
} ActionChoice;

static void
on_action_chosen (ClutterEvent *event,
                  gpointer      user_data)
{
  ActionChoice *choice = user_data;

  action_combo_box_set_action (choice->combo, choice->action);
  action_combo_box_popdown (choice->combo);
  g_signal_emit (choice->combo, combo_signals[ACTION_SELECTED], 0, (int) choice->action);
}

static void
action_combo_box_set_button_actions_active (ShellPadActionComboBox *self,
                                            gboolean               active)
{
  for (guint i = 0; i < self->button_items->len; i++)
    shell_popup_base_menu_item_set_sensitive (g_ptr_array_index (self->button_items, i), active);
}

static void
action_combo_box_clicked (StButton *button,
                          int       clicked_button)
{
  ShellPadActionComboBox *self = PAD_ACTION_COMBO_BOX (button);

  if (st_button_get_checked (button))
    shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (self->edit_menu), SHELL_POPUP_ANIMATION_FULL);
  else
    action_combo_box_popdown (self);
}

static void
action_combo_box_destroy (ClutterActor *actor)
{
  ShellPadActionComboBox *self = PAD_ACTION_COMBO_BOX (actor);

  if (self->edit_menu)
    {
      shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (self->edit_menu));
      g_clear_object (&self->edit_menu);
    }
  g_clear_object (&self->edit_menu_manager);
  g_clear_pointer (&self->button_items, g_ptr_array_unref);

  CLUTTER_ACTOR_CLASS (action_combo_box_parent_class)->destroy (actor);
}

static void
action_combo_box_class_init (ShellPadActionComboBoxClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = action_combo_box_destroy;
  ST_BUTTON_CLASS (klass)->clicked = action_combo_box_clicked;

  combo_signals[ACTION_SELECTED] =
    g_signal_new ("action-selected", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
}

static void
action_combo_box_init (ShellPadActionComboBox *self)
{
  ClutterActor *box, *arrow, *menu_actor;

  st_widget_set_style_class_name (ST_WIDGET (self), "button");
  st_button_set_toggle_mode (ST_BUTTON (self), TRUE);

  box = g_object_new (ST_TYPE_WIDGET,
                      "layout-manager", g_object_new (CLUTTER_TYPE_BOX_LAYOUT,
                                                      "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                                      "spacing", 6,
                                                      NULL),
                      NULL);
  st_bin_set_child (ST_BIN (self), box);

  self->label = g_object_new (ST_TYPE_LABEL, "style-class", "combo-box-label", NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->label));

  arrow = g_object_new (ST_TYPE_ICON,
                        "style-class", "popup-menu-arrow",
                        "icon-name", "pan-down-symbolic",
                        "accessible-role", ATK_ROLE_ARROW,
                        "y-expand", TRUE,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (box, arrow);

  self->edit_menu = g_object_ref_sink (shell_popup_menu_new (CLUTTER_ACTOR (self), 0.0f, ST_SIDE_TOP));
  g_signal_connect_object (self->edit_menu, "menu-closed",
                           G_CALLBACK (on_chooser_menu_closed), self, G_CONNECT_SWAPPED);
  menu_actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self->edit_menu));
  clutter_actor_hide (menu_actor);
  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), menu_actor);

  self->edit_menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);
  shell_popup_menu_manager_add_menu (self->edit_menu_manager,
                                     SHELL_POPUP_MENU_BASE (self->edit_menu), -1);

  self->button_items = g_ptr_array_new ();
  for (guint i = 0; i < G_N_ELEMENTS (action_labels); i++)
    {
      ActionChoice *choice = g_new0 (ActionChoice, 1);
      ShellPopupMenuItem *item;

      choice->combo = self;
      choice->action = action_labels[i].action;
      item = shell_popup_menu_base_add_action (SHELL_POPUP_MENU_BASE (self->edit_menu),
                                               _(action_labels[i].label),
                                               on_action_chosen, choice, g_free);

      /* These actions only apply to pad buttons */
      if (action_labels[i].button_only)
        g_ptr_array_add (self->button_items, item);
    }

  action_combo_box_set_action (self, G_DESKTOP_PAD_BUTTON_ACTION_NONE);
}

/* ---------------------------------------------------------------------- */
/* ActionEditor: the combo box, the keystroke entry and Done              */

#define PAD_TYPE_ACTION_EDITOR (action_editor_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadActionEditor, action_editor, PAD, ACTION_EDITOR, StWidget)

struct _ShellPadActionEditor
{
  StWidget parent_instance;

  ShellPadActionComboBox *combo;
  ShellPadKeybindingEntry *keybinding_edit;
  StButton *done_button;

  GSettings *button_settings;
  GDesktopPadButtonAction current_action;
  char *current_keybinding;
};

G_DEFINE_FINAL_TYPE (ShellPadActionEditor, action_editor, ST_TYPE_WIDGET)

enum { EDITOR_DONE, N_EDITOR_SIGNALS };
static guint editor_signals[N_EDITOR_SIGNALS];

static void
action_editor_update_keybinding_entry_state (ShellPadActionEditor *self)
{
  ClutterActor *entry = CLUTTER_ACTOR (self->keybinding_edit);

  if (self->current_action == G_DESKTOP_PAD_BUTTON_ACTION_KEYBINDING)
    {
      st_entry_set_text (ST_ENTRY (entry), self->current_keybinding ? self->current_keybinding : "");
      clutter_actor_show (entry);
      clutter_actor_grab_key_focus (entry);
    }
  else
    {
      clutter_actor_hide (entry);
    }
}

static void
action_editor_set_settings (ShellPadActionEditor *self,
                            GSettings            *settings,
                            gboolean             is_button)
{
  g_set_object (&self->button_settings, settings);

  self->current_action = g_settings_get_enum (settings, "action");
  g_free (self->current_keybinding);
  self->current_keybinding = g_settings_get_string (settings, "keybinding");
  action_combo_box_set_action (self->combo, self->current_action);
  action_editor_update_keybinding_entry_state (self);

  action_combo_box_set_button_actions_active (self->combo, is_button);
}

static void
action_editor_close (ShellPadActionEditor *self)
{
  action_combo_box_popdown (self->combo);
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

static void
on_keybinding_edited (ShellPadActionEditor *self,
                      const char           *keybinding)
{
  g_free (self->current_keybinding);
  self->current_keybinding = g_strdup (keybinding);
}

static void
on_action_selected (ShellPadActionEditor *self,
                    int                  action)
{
  self->current_action = action;
  action_editor_update_keybinding_entry_state (self);
}

static void
action_editor_store_settings (ShellPadActionEditor *self)
{
  const char *keybinding = NULL;

  if (!self->button_settings)
    return;

  if (self->current_action == G_DESKTOP_PAD_BUTTON_ACTION_KEYBINDING)
    keybinding = self->current_keybinding;

  g_settings_set_enum (self->button_settings, "action", self->current_action);

  if (keybinding && *keybinding)
    g_settings_set_string (self->button_settings, "keybinding", keybinding);
  else
    g_settings_reset (self->button_settings, "keybinding");
}

static void
on_editing_done (ShellPadActionEditor *self)
{
  action_editor_store_settings (self);
  action_editor_close (self);
  g_signal_emit (self, editor_signals[EDITOR_DONE], 0);
}

static void
action_editor_finalize (GObject *object)
{
  ShellPadActionEditor *self = PAD_ACTION_EDITOR (object);

  g_clear_object (&self->button_settings);
  g_free (self->current_keybinding);

  G_OBJECT_CLASS (action_editor_parent_class)->finalize (object);
}

static void
action_editor_class_init (ShellPadActionEditorClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = action_editor_finalize;

  editor_signals[EDITOR_DONE] =
    g_signal_new ("done", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
action_editor_init (ShellPadActionEditor *self)
{
  clutter_actor_set_layout_manager (CLUTTER_ACTOR (self),
                                    g_object_new (CLUTTER_TYPE_BOX_LAYOUT,
                                                  "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                                  "spacing", 12,
                                                  NULL));

  self->combo = g_object_new (PAD_TYPE_ACTION_COMBO_BOX, NULL);
  g_signal_connect_swapped (self->combo, "action-selected",
                            G_CALLBACK (on_action_selected), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->combo));

  self->keybinding_edit = g_object_new (PAD_TYPE_KEYBINDING_ENTRY,
                                        "hint-text", _("New shortcut…"),
                                        "style", "width: 10em",
                                        NULL);
  g_signal_connect_swapped (self->keybinding_edit, "keybinding-edited",
                            G_CALLBACK (on_keybinding_edited), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->keybinding_edit));

  self->done_button = g_object_new (ST_TYPE_BUTTON,
                                    "label", _("Done"),
                                    "style-class", "button",
                                    "x-expand", FALSE,
                                    NULL);
  g_signal_connect_swapped (self->done_button, "clicked",
                            G_CALLBACK (on_editing_done), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->done_button));
}

/* ---------------------------------------------------------------------- */
/* PadDiagram: the tablet's own SVG with labels beside each leader line   */

typedef struct
{
  ClutterActor *label;
  int feature;               /* MetaPadFeatureType or BUTTON_FEATURE */
  int idx;
  MetaPadDirection dir;
  double x, y;
  Arrangement arrangement;
} DiagramLabel;

#define PAD_TYPE_DIAGRAM (pad_diagram_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadDiagram, pad_diagram, PAD, DIAGRAM, StDrawingArea)

struct _ShellPadDiagram
{
  StDrawingArea parent_instance;

  gboolean left_handed;
  char *image_path;
  char *css;
  double image_width, image_height;
  RsvgHandle *handle;

  GArray *labels;            /* DiagramLabel */
  int cur_edited;            /* index into labels, or -1 */
  GArray *active_buttons;    /* int */

  ClutterActor *editor_actor;

  double actor_width, actor_height;
  double scale;
  gboolean have_scale;
};

G_DEFINE_FINAL_TYPE (ShellPadDiagram, pad_diagram, ST_TYPE_DRAWING_AREA)

static gboolean
get_handle_size (RsvgHandle *handle,
                 double     *width,
                 double     *height)
{
  RsvgRectangle ink, logical;

  if (rsvg_handle_get_intrinsic_size_in_pixels (handle, width, height))
    return TRUE;

  if (!rsvg_handle_get_geometry_for_layer (handle, NULL,
                                           &(RsvgRectangle) { 0, 0, 1, 1 },
                                           &ink, &logical, NULL))
    return FALSE;

  *width = logical.width;
  *height = logical.height;
  return TRUE;
}

static char *
active_color_string (void)
{
  StThemeContext *context =
    st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
  CoglColor accent, fg, color;
  float hue, saturation, luminance;

  /* The accent color, lightened by 15% */
  st_theme_context_get_accent_color (context, &accent, &fg);
  cogl_color_to_hsl (&accent, &hue, &saturation, &luminance);
  cogl_color_init_from_hsl (&color, hue, saturation, CLAMP (luminance + 0.15f, 0.f, 1.f));

  return g_strdup_printf ("#%02x%02x%02x", color.red, color.green, color.blue);
}

static RsvgHandle *
pad_diagram_compose_styled_diagram (ShellPadDiagram *self)
{
  g_autoptr (GString) svg = NULL;
  g_autoptr (GInputStream) istream = NULL;
  g_autoptr (GFile) base_file = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *active = NULL;
  g_autofree char *href = NULL;
  RsvgHandle *handle;

  if (!g_file_test (self->image_path, G_FILE_TEST_EXISTS))
    return NULL;

  svg = g_string_new ("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?>"
                      "<svg version=\"1.1\" xmlns=\"http://www.w3.org/2000/svg\" "
                      "xmlns:xi=\"http://www.w3.org/2001/XInclude\" ");
  g_string_append_printf (svg, "width=\"%g\" height=\"%g\"> <style type=\"text/css\">",
                          self->image_width, self->image_height);

  g_string_append (svg, self->css);

  active = active_color_string ();
  for (guint i = 0; i < self->active_buttons->len; i++)
    {
      char ch = 'A' + g_array_index (self->active_buttons, int, i);

      g_string_append_printf (svg, ".%c.Leader { stroke: %s !important; }", ch, active);
      g_string_append_printf (svg, ".%c.Button { stroke: %s !important; fill: %s !important; }",
                              ch, active, active);
    }

  href = g_markup_escape_text (self->image_path, -1);
  g_string_append_printf (svg, "</style><xi:include href=\"%s\" /></svg>", href);

  istream = g_memory_input_stream_new_from_data (g_strdup (svg->str), svg->len, g_free);
  base_file = g_file_new_for_path (self->image_path);
  handle = rsvg_handle_new_from_stream_sync (istream, base_file, RSVG_HANDLE_FLAGS_NONE,
                                             NULL, &error);
  if (!handle)
    g_warning ("Pad OSD: could not load the pad diagram %s: %s", self->image_path, error->message);

  return handle;
}

static gboolean
get_item_label_coords (ShellPadDiagram *self,
                       const char      *label_name,
                       const char      *leader_name,
                       double          *out_x,
                       double          *out_y,
                       Arrangement     *out_arrangement)
{
  g_autofree char *label_id = g_strdup_printf ("#%s", label_name);
  g_autofree char *leader_id = g_strdup_printf ("#%s", leader_name);
  RsvgRectangle viewport = { 0, 0, self->image_width, self->image_height };
  RsvgRectangle label_rect, leader_rect, logical;
  Arrangement arrangement;
  double x, y;

  if (!self->handle)
    return FALSE;

  if (!rsvg_handle_get_geometry_for_layer (self->handle, label_id, &viewport,
                                           &label_rect, &logical, NULL))
    return FALSE;

  if (!rsvg_handle_get_geometry_for_layer (self->handle, leader_id, &viewport,
                                           &leader_rect, &logical, NULL))
    return FALSE;

  if (label_rect.x > leader_rect.x + leader_rect.width)
    arrangement = ARRANGE_LTR;
  else
    arrangement = ARRANGE_RTL;

  x = label_rect.x;
  y = label_rect.y + label_rect.height;

  if (self->left_handed)
    {
      arrangement = 1 - arrangement;
      x = self->image_width - x;
      y = self->image_height - y;
    }

  *out_x = x;
  *out_y = y;
  *out_arrangement = arrangement;
  return TRUE;
}

static void
get_label_names (int                feature,
                 int                idx,
                 MetaPadDirection   dir,
                 char             **label_name,
                 char             **leader_name)
{
  g_autofree char *num = idx > 0 ? g_strdup_printf ("%d", idx + 1) : g_strdup ("");
  const char *kind, *dir_str;

  switch (feature)
    {
    case META_PAD_FEATURE_RING:
      kind = "Ring";
      dir_str = dir == META_PAD_DIRECTION_CW ? "CW" : "CCW";
      break;
    case META_PAD_FEATURE_STRIP:
      kind = "Strip";
      dir_str = dir == META_PAD_DIRECTION_UP ? "Up" : "Down";
      break;
    case META_PAD_FEATURE_DIAL:
      kind = "Dial";
      dir_str = dir == META_PAD_DIRECTION_CW ? "CW" : "CCW";
      break;
    default:
      *label_name = g_strdup_printf ("Label%c", 'A' + idx);
      *leader_name = g_strdup_printf ("Leader%c", 'A' + idx);
      return;
    }

  *label_name = g_strdup_printf ("Label%s%s%s", kind, num, dir_str);
  *leader_name = g_strdup_printf ("Leader%s%s%s", kind, num, dir_str);
}

static gboolean
pad_diagram_add_label (ShellPadDiagram  *self,
                       int              feature,
                       int              idx,
                       MetaPadDirection dir)
{
  g_autofree char *label_name = NULL;
  g_autofree char *leader_name = NULL;
  DiagramLabel label = { 0 };

  get_label_names (feature, idx, dir, &label_name, &leader_name);
  if (!get_item_label_coords (self, label_name, leader_name,
                              &label.x, &label.y, &label.arrangement))
    return FALSE;

  label.label = CLUTTER_ACTOR (st_label_new (NULL));
  label.feature = feature;
  label.idx = idx;
  label.dir = dir;
  g_array_append_val (self->labels, label);
  clutter_actor_add_child (CLUTTER_ACTOR (self), label.label);

  return TRUE;
}

static void
pad_diagram_init_labels (ShellPadDiagram *self)
{
  static const struct
  {
    MetaPadFeatureType feature;
    MetaPadDirection first, second;
  } features[] = {
    { META_PAD_FEATURE_RING, META_PAD_DIRECTION_CW, META_PAD_DIRECTION_CCW },
    { META_PAD_FEATURE_STRIP, META_PAD_DIRECTION_UP, META_PAD_DIRECTION_DOWN },
    { META_PAD_FEATURE_DIAL, META_PAD_DIRECTION_CW, META_PAD_DIRECTION_CCW },
  };

  for (int i = 0; pad_diagram_add_label (self, BUTTON_FEATURE, i, 0); i++)
    ;

  for (guint f = 0; f < G_N_ELEMENTS (features); f++)
    {
      for (int i = 0; ; i++)
        {
          if (!pad_diagram_add_label (self, features[f].feature, i, features[f].first) ||
              !pad_diagram_add_label (self, features[f].feature, i, features[f].second))
            break;
        }
    }
}

static void
pad_diagram_set_image (ShellPadDiagram *self,
                       const char      *image_path)
{
  g_autoptr (GError) error = NULL;
  RsvgHandle *original;
  gboolean have_size;

  self->image_path = g_strdup (image_path);
  if (!image_path)
    return;

  original = rsvg_handle_new_from_file (image_path, &error);
  if (!original)
    {
      g_warning ("Pad OSD: could not load the pad diagram %s: %s", image_path, error->message);
      return;
    }

  have_size = get_handle_size (original, &self->image_width, &self->image_height);
  g_object_unref (original);
  if (!have_size)
    return;

  self->handle = pad_diagram_compose_styled_diagram (self);
  pad_diagram_init_labels (self);
}

static void
pad_diagram_update_scale (ShellPadDiagram *self)
{
  double width, height;

  self->actor_width = clutter_actor_get_width (CLUTTER_ACTOR (self));
  self->actor_height = clutter_actor_get_height (CLUTTER_ACTOR (self));

  if (!get_handle_size (self->handle, &width, &height) || width <= 0 || height <= 0)
    return;

  self->scale = MIN (self->actor_width / width, self->actor_height / height);
  self->have_scale = TRUE;
}

static void
pad_diagram_allocate_child (ShellPadDiagram *self,
                            ClutterActor    *child,
                            double          x,
                            double          y,
                            Arrangement     arrangement)
{
  float nat_width, nat_height;
  double width, height;
  ClutterActorBox box;

  clutter_actor_get_preferred_height (child, -1, NULL, &nat_height);
  clutter_actor_get_preferred_width (child, nat_height, NULL, &nat_width);

  get_handle_size (self->handle, &width, &height);
  x = x * self->scale + self->actor_width / 2 - width / 2 * self->scale;
  y = y * self->scale + self->actor_height / 2 - height / 2 * self->scale;

  if (arrangement == ARRANGE_LTR)
    {
      box.x1 = x;
      box.x2 = x + nat_width;
    }
  else
    {
      box.x1 = x - nat_width;
      box.x2 = x;
    }

  box.y1 = y - nat_height / 2;
  box.y2 = y + nat_height / 2;
  clutter_actor_allocate (child, &box);
}

static void
pad_diagram_allocate (ClutterActor          *actor,
                      const ClutterActorBox *box)
{
  ShellPadDiagram *self = PAD_DIAGRAM (actor);

  CLUTTER_ACTOR_CLASS (pad_diagram_parent_class)->allocate (actor, box);

  if (!self->handle)
    return;

  pad_diagram_update_scale (self);

  for (guint i = 0; i < self->labels->len; i++)
    {
      DiagramLabel *label = &g_array_index (self->labels, DiagramLabel, i);

      pad_diagram_allocate_child (self, label->label, label->x, label->y, label->arrangement);
    }

  if (self->editor_actor && self->cur_edited >= 0)
    {
      DiagramLabel *label = &g_array_index (self->labels, DiagramLabel, self->cur_edited);

      pad_diagram_allocate_child (self, self->editor_actor, label->x, label->y, label->arrangement);
    }
}

static void
pad_diagram_repaint (StDrawingArea *area)
{
  ShellPadDiagram *self = PAD_DIAGRAM (area);
  cairo_t *cr;
  guint width, height;
  double image_width, image_height;

  if (!self->handle)
    return;

  if (!self->have_scale)
    pad_diagram_update_scale (self);

  if (!get_handle_size (self->handle, &image_width, &image_height))
    return;

  st_drawing_area_get_surface_size (area, &width, &height);
  cr = st_drawing_area_get_context (area);

  cairo_save (cr);
  cairo_translate (cr, width / 2.0, height / 2.0);
  cairo_scale (cr, self->scale, self->scale);
  if (self->left_handed)
    cairo_rotate (cr, G_PI);
  cairo_translate (cr, -image_width / 2, -image_height / 2);
  rsvg_handle_render_document (self->handle, cr,
                               &(RsvgRectangle) { 0, 0, image_width, image_height },
                               NULL);
  cairo_restore (cr);
}

static void
pad_diagram_invalidate_svg (ShellPadDiagram *self)
{
  if (!self->handle)
    return;

  g_clear_object (&self->handle);
  self->handle = pad_diagram_compose_styled_diagram (self);
  st_drawing_area_queue_repaint (ST_DRAWING_AREA (self));
}

static void
pad_diagram_activate_button (ShellPadDiagram *self,
                             int             button)
{
  g_array_append_val (self->active_buttons, button);
  pad_diagram_invalidate_svg (self);
}

static void
pad_diagram_deactivate_button (ShellPadDiagram *self,
                               int             button)
{
  for (guint i = 0; i < self->active_buttons->len; )
    {
      if (g_array_index (self->active_buttons, int, i) == button)
        g_array_remove_index (self->active_buttons, i);
      else
        i++;
    }
  pad_diagram_invalidate_svg (self);
}

typedef char * (*DiagramTextFunc) (int              feature,
                                   int              idx,
                                   MetaPadDirection dir,
                                   gpointer         user_data);

static void
pad_diagram_update_labels (ShellPadDiagram *self,
                           DiagramTextFunc get_text,
                           gpointer        user_data)
{
  for (guint i = 0; i < self->labels->len; i++)
    {
      DiagramLabel *label = &g_array_index (self->labels, DiagramLabel, i);
      g_autofree char *str = get_text (label->feature, label->idx, label->dir, user_data);

      st_label_set_text (ST_LABEL (label->label), str);
    }

  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
pad_diagram_stop_edition (ShellPadDiagram *self,
                          const char      *str)
{
  clutter_actor_hide (self->editor_actor);

  if (self->cur_edited >= 0)
    {
      DiagramLabel *label = &g_array_index (self->labels, DiagramLabel, self->cur_edited);

      if (str)
        st_label_set_text (ST_LABEL (label->label), str);
      clutter_actor_show (label->label);
      self->cur_edited = -1;
    }

  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
pad_diagram_start_edition (ShellPadDiagram  *self,
                           int              feature,
                           int              idx,
                           MetaPadDirection dir)
{
  if (self->cur_edited >= 0)
    return;

  for (guint i = 0; i < self->labels->len; i++)
    {
      DiagramLabel *label = &g_array_index (self->labels, DiagramLabel, i);

      if (label->feature == feature && label->idx == idx &&
          (feature == BUTTON_FEATURE || label->dir == dir))
        {
          self->cur_edited = i;
          break;
        }
    }

  if (self->cur_edited < 0)
    return;

  clutter_actor_show (self->editor_actor);
  clutter_actor_hide (g_array_index (self->labels, DiagramLabel, self->cur_edited).label);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
pad_diagram_finalize (GObject *object)
{
  ShellPadDiagram *self = PAD_DIAGRAM (object);

  g_clear_object (&self->handle);
  g_free (self->image_path);
  g_free (self->css);
  g_array_unref (self->labels);
  g_array_unref (self->active_buttons);

  G_OBJECT_CLASS (pad_diagram_parent_class)->finalize (object);
}

static void
pad_diagram_class_init (ShellPadDiagramClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = pad_diagram_finalize;
  CLUTTER_ACTOR_CLASS (klass)->allocate = pad_diagram_allocate;
  ST_DRAWING_AREA_CLASS (klass)->repaint = pad_diagram_repaint;
}

static void
pad_diagram_init (ShellPadDiagram *self)
{
  g_autoptr (GBytes) css = NULL;

  css = g_resources_lookup_data ("/org/gnome/shell/theme/pad-osd.css",
                                 G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
  self->css = css ? g_strndup (g_bytes_get_data (css, NULL), g_bytes_get_size (css))
                  : g_strdup ("");
  self->labels = g_array_new (FALSE, TRUE, sizeof (DiagramLabel));
  self->active_buttons = g_array_new (FALSE, FALSE, sizeof (int));
  self->cur_edited = -1;
}

static ShellPadDiagram *
pad_diagram_new (const char   *image_path,
                 gboolean      left_handed,
                 ClutterActor *editor_actor)
{
  ShellPadDiagram *self = g_object_new (PAD_TYPE_DIAGRAM,
                                   "x-expand", TRUE,
                                   "y-expand", TRUE,
                                   NULL);

  self->left_handed = left_handed;
  pad_diagram_set_image (self, image_path);

  clutter_actor_hide (editor_actor);
  self->editor_actor = editor_actor;
  clutter_actor_add_child (CLUTTER_ACTOR (self), editor_actor);

  return self;
}

/* ---------------------------------------------------------------------- */
/* ShellPadOsd                                                            */

typedef struct
{
  int feature;
  int number;
  MetaPadDirection dir;
  guint mode;
} EditedAction;

struct _ShellPadOsd
{
  StBoxLayout parent_instance;

  ClutterInputDevice *pad_device;
  GPtrArray *group_pads;
  GSettings *settings;
  char *image_path;
  gboolean edition_mode;

  ClutterSeat *seat;

  StBoxLayout *title_box;
  StLabel *title_label;
  StLabel *tip_label;
  ShellPadChooser *pad_chooser;
  ShellPadActionEditor *action_editor;
  ShellPadDiagram *pad_diagram;
  StButton *edit_button;

  gboolean have_edited_action;
  EditedAction edited_action;
  GSettings *edited_action_settings;

  ClutterGrab *grab;
};

G_DEFINE_FINAL_TYPE (ShellPadOsd, shell_pad_osd, ST_TYPE_BOX_LAYOUT)

enum { PAD_OSD_PAD_SELECTED, PAD_OSD_CLOSED, N_PAD_OSD_SIGNALS };
static guint pad_osd_signals[N_PAD_OSD_SIGNALS];

static void pad_osd_start_strip_edition (ShellPadOsd *self, int strip, MetaPadDirection dir, guint mode);
static void pad_osd_start_ring_edition  (ShellPadOsd *self, int ring, MetaPadDirection dir, guint mode);
static void pad_osd_start_dial_edition  (ShellPadOsd *self, int dial, MetaPadDirection dir, guint mode);

static gboolean
pad_osd_has_group_pad (ShellPadOsd        *self,
                       ClutterInputDevice *device)
{
  return device && g_ptr_array_find (self->group_pads, device, NULL);
}

static void
pad_osd_request_for_other_pad (ShellPadOsd        *self,
                               ClutterInputDevice *pad)
{
  g_autoptr (ClutterInputDevice) other = NULL;
  gboolean edition_mode;

  if (pad == self->pad_device || !pad_osd_has_group_pad (self, pad))
    return;

  other = g_object_ref (pad);
  edition_mode = self->edition_mode;
  clutter_actor_destroy (CLUTTER_ACTOR (self));
  meta_display_request_pad_osd (shell_global_get_display (shell_global_get ()),
                                other, edition_mode);
}

static void
on_pad_selected (ShellPadOsd        *self,
                 ClutterInputDevice *pad)
{
  pad_osd_request_for_other_pad (self, pad);
}

static void
pad_osd_update_pad_chooser (ShellPadOsd *self)
{
  if (self->group_pads->len > 1)
    {
      if (!self->pad_chooser)
        {
          self->pad_chooser = pad_chooser_new (self->pad_device, self->group_pads);
          g_signal_connect_object (self->pad_chooser, "pad-selected",
                                   G_CALLBACK (on_pad_selected), self, G_CONNECT_SWAPPED);
          clutter_actor_add_child (CLUTTER_ACTOR (self->title_box),
                                   CLUTTER_ACTOR (self->pad_chooser));
        }
      else
        {
          pad_chooser_update (self->pad_chooser, self->group_pads);
        }
    }
  else if (self->pad_chooser)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (self->pad_chooser));
      self->pad_chooser = NULL;
    }
}

static char *
pad_osd_get_action_text (int              feature,
                         int              number,
                         MetaPadDirection dir,
                         gpointer         user_data)
{
  ShellPadOsd *self = user_data;
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  char *str;

  if (feature == BUTTON_FEATURE)
    str = meta_display_get_pad_button_label (display, self->pad_device, number);
  else
    str = meta_display_get_pad_feature_label (display, self->pad_device, feature, dir, number);

  return str ? str : g_strdup (_("None"));
}

static void
pad_osd_update_action_labels (ShellPadOsd *self)
{
  pad_diagram_update_labels (self->pad_diagram, pad_osd_get_action_text, self);
}

static void
pad_osd_sync_edition_mode (ShellPadOsd *self)
{
  ClutterActor *edit_button = CLUTTER_ACTOR (self->edit_button);

  clutter_actor_set_reactive (edit_button, !self->edition_mode);
  clutter_actor_save_easing_state (edit_button);
  clutter_actor_set_easing_duration (edit_button, 200);
  clutter_actor_set_opacity (edit_button, self->edition_mode ? 128 : 255);
  clutter_actor_restore_easing_state (edit_button);

  if (self->edition_mode)
    {
      st_label_set_text (self->title_label, _("Press a button to configure"));
      st_label_set_text (self->tip_label, _("Press Esc to exit"));
    }
  else
    {
      st_label_set_text (self->title_label, clutter_input_device_get_device_name (self->pad_device));
      st_label_set_text (self->tip_label, _("Press any key to exit"));
    }
}

static gboolean
pad_osd_is_edited_action (ShellPadOsd      *self,
                          int               feature,
                          int               number,
                          MetaPadDirection  dir)
{
  if (!self->have_edited_action)
    return FALSE;

  return self->edited_action.feature == feature &&
         self->edited_action.number == number &&
         self->edited_action.dir == dir;
}

static void
pad_osd_end_action_edition (ShellPadOsd *self)
{
  action_editor_close (self->action_editor);

  if (self->have_edited_action)
    {
      EditedAction action = self->edited_action;
      g_autofree char *str = pad_osd_get_action_text (action.feature, action.number,
                                                      action.dir, self);
      gboolean has_next_action =
        (action.feature == META_PAD_FEATURE_RING && action.dir == META_PAD_DIRECTION_CCW) ||
        (action.feature == META_PAD_FEATURE_STRIP && action.dir == META_PAD_DIRECTION_UP) ||
        (action.feature == META_PAD_FEATURE_DIAL && action.dir == META_PAD_DIRECTION_CCW);

      pad_diagram_stop_edition (self->pad_diagram, str);
      self->have_edited_action = FALSE;

      /* Maybe follow up on next ring/strip direction */
      if (has_next_action)
        {
          if (action.feature == META_PAD_FEATURE_RING)
            pad_osd_start_ring_edition (self, action.number, META_PAD_DIRECTION_CW, action.mode);
          else if (action.feature == META_PAD_FEATURE_DIAL)
            pad_osd_start_dial_edition (self, action.number, META_PAD_DIRECTION_CW, action.mode);
          else
            pad_osd_start_strip_edition (self, action.number, META_PAD_DIRECTION_DOWN, action.mode);
        }
    }

  g_clear_object (&self->edited_action_settings);
}

static void
pad_osd_start_action_edition (ShellPadOsd      *self,
                              const char       *key,
                              int               feature,
                              int               number,
                              MetaPadDirection  dir,
                              guint             mode)
{
  g_autofree char *settings_path = NULL;
  g_autofree char *base_path = NULL;

  if (pad_osd_is_edited_action (self, feature, number, dir))
    return;

  pad_osd_end_action_edition (self);
  self->edited_action = (EditedAction) { feature, number, dir, mode };
  self->have_edited_action = TRUE;

  g_object_get (self->settings, "path", &base_path, NULL);
  settings_path = g_strdup_printf ("%s%s/", base_path, key);
  g_clear_object (&self->edited_action_settings);
  self->edited_action_settings =
    g_settings_new_with_path ("org.gnome.desktop.peripherals.tablet.pad-button", settings_path);
  action_editor_set_settings (self->action_editor, self->edited_action_settings,
                              feature == BUTTON_FEATURE);
  pad_diagram_start_edition (self->pad_diagram, feature, number, dir);
}

static void
pad_osd_start_button_edition (ShellPadOsd *self,
                              int          button)
{
  g_autofree char *key = g_strdup_printf ("button%c", 'A' + button);

  pad_osd_start_action_edition (self, key, BUTTON_FEATURE, button, 0, 0);
}

static void
pad_osd_start_ring_edition (ShellPadOsd      *self,
                            int               ring,
                            MetaPadDirection  dir,
                            guint             mode)
{
  g_autofree char *key = g_strdup_printf ("ring%c-%s-mode-%u", 'A' + ring,
                                          dir == META_PAD_DIRECTION_CCW ? "ccw" : "cw", mode);

  pad_osd_start_action_edition (self, key, META_PAD_FEATURE_RING, ring, dir, mode);
}

static void
pad_osd_start_strip_edition (ShellPadOsd      *self,
                             int               strip,
                             MetaPadDirection  dir,
                             guint             mode)
{
  g_autofree char *key = g_strdup_printf ("strip%c-%s-mode-%u", 'A' + strip,
                                          dir == META_PAD_DIRECTION_UP ? "up" : "down", mode);

  pad_osd_start_action_edition (self, key, META_PAD_FEATURE_STRIP, strip, dir, mode);
}

static void
pad_osd_start_dial_edition (ShellPadOsd      *self,
                            int               dial,
                            MetaPadDirection  dir,
                            guint             mode)
{
  g_autofree char *key = g_strdup_printf ("dial%c-%s-mode-%u", 'A' + dial,
                                          dir == META_PAD_DIRECTION_CCW ? "ccw" : "cw", mode);

  pad_osd_start_action_edition (self, key, META_PAD_FEATURE_DIAL, dial, dir, mode);
}

/**
 * shell_pad_osd_set_edition_mode:
 * @self: a #ShellPadOsd
 * @edition_mode: whether pressing a control edits what it does
 */
void
shell_pad_osd_set_edition_mode (ShellPadOsd *self,
                                gboolean     edition_mode)
{
  g_return_if_fail (SHELL_IS_PAD_OSD (self));

  if (self->edition_mode == edition_mode)
    return;

  self->edition_mode = edition_mode;
  pad_osd_sync_edition_mode (self);
}

static gboolean
shell_pad_osd_captured_event (ClutterActor *actor,
                              ClutterEvent *event)
{
  ShellPadOsd *self = SHELL_PAD_OSD (actor);
  ClutterEventType type = clutter_event_type (event);
  ClutterInputDevice *source = clutter_event_get_source_device (event);
  gboolean is_mode_switch = FALSE;
  guint number, mode;

  if (type == CLUTTER_PAD_BUTTON_PRESS || type == CLUTTER_PAD_BUTTON_RELEASE)
    is_mode_switch =
      clutter_input_device_get_mode_switch_button_group (self->pad_device,
                                                         clutter_event_get_button (event)) >= 0;

  if (type == CLUTTER_PAD_BUTTON_PRESS && source == self->pad_device)
    {
      int button = clutter_event_get_button (event);

      pad_diagram_activate_button (self->pad_diagram, button);

      /* Buttons that switch between modes cannot be edited */
      if (self->edition_mode && !is_mode_switch)
        pad_osd_start_button_edition (self, button);
      return CLUTTER_EVENT_STOP;
    }
  else if (type == CLUTTER_PAD_BUTTON_RELEASE && source == self->pad_device)
    {
      pad_diagram_deactivate_button (self->pad_diagram, clutter_event_get_button (event));

      if (is_mode_switch)
        {
          pad_osd_end_action_edition (self);
          pad_osd_update_action_labels (self);
        }
      return CLUTTER_EVENT_STOP;
    }
  else if (type == CLUTTER_KEY_PRESS &&
           (!self->edition_mode || clutter_event_get_key_symbol (event) == CLUTTER_KEY_Escape))
    {
      if (self->have_edited_action)
        pad_osd_end_action_edition (self);
      else
        clutter_actor_destroy (actor);
      return CLUTTER_EVENT_STOP;
    }
  else if (source == self->pad_device && type == CLUTTER_PAD_STRIP)
    {
      if (self->edition_mode &&
          clutter_event_get_pad_details (event, &number, &mode, NULL, NULL))
        pad_osd_start_strip_edition (self, number, META_PAD_DIRECTION_UP, mode);
    }
  else if (source == self->pad_device && type == CLUTTER_PAD_RING)
    {
      if (self->edition_mode &&
          clutter_event_get_pad_details (event, &number, &mode, NULL, NULL))
        pad_osd_start_ring_edition (self, number, META_PAD_DIRECTION_CCW, mode);
    }
  else if (source == self->pad_device && type == CLUTTER_PAD_DIAL)
    {
      if (self->edition_mode &&
          clutter_event_get_pad_details (event, &number, &mode, NULL, NULL))
        pad_osd_start_dial_edition (self, number, META_PAD_DIRECTION_CCW, mode);
    }

  /* If the event comes from another pad in the same group,
   * show the OSD for it. */
  if (source != self->pad_device && pad_osd_has_group_pad (self, source))
    {
      pad_osd_request_for_other_pad (self, source);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_device_added (ShellPadOsd        *self,
                 ClutterInputDevice *device)
{
  if (clutter_input_device_get_device_type (device) == CLUTTER_PAD_DEVICE &&
      clutter_input_device_is_grouped (self->pad_device, device))
    {
      g_ptr_array_add (self->group_pads, g_object_ref (device));
      pad_osd_update_pad_chooser (self);
    }
}

static void
on_device_removed (ShellPadOsd        *self,
                   ClutterInputDevice *device)
{
  guint index;

  /* If the device is being removed, destroy the padOsd. */
  if (device == self->pad_device)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (self));
    }
  else if (g_ptr_array_find (self->group_pads, device, &index))
    {
      /* Or update the pad chooser if the device belongs to the same group. */
      g_ptr_array_remove_index (self->group_pads, index);
      pad_osd_update_pad_chooser (self);
    }
}

static void
on_edit_clicked (ShellPadOsd *self)
{
  shell_pad_osd_set_edition_mode (self, TRUE);
}

static void
on_editor_done (ShellPadOsd *self)
{
  pad_osd_end_action_edition (self);
}

static void
shell_pad_osd_destroy (ClutterActor *actor)
{
  ShellPadOsd *self = SHELL_PAD_OSD (actor);
  gboolean was_open = self->seat != NULL;

  if (self->seat)
    {
      g_signal_handlers_disconnect_by_func (self->seat, on_device_added, self);
      g_signal_handlers_disconnect_by_func (self->seat, on_device_removed, self);
      self->seat = NULL;
    }

  if (self->grab)
    {
      shell_global_pop_modal (shell_global_get (), self->grab);
      self->grab = NULL;
    }

  /* Destroy runs again on the last unref, after the editor went with the
   * diagram: close it once and forget it */
  if (self->action_editor)
    {
      action_editor_close (self->action_editor);
      self->action_editor = NULL;
    }

  if (was_open)
    g_signal_emit (self, pad_osd_signals[PAD_OSD_CLOSED], 0);

  CLUTTER_ACTOR_CLASS (shell_pad_osd_parent_class)->destroy (actor);
}

static void
shell_pad_osd_finalize (GObject *object)
{
  ShellPadOsd *self = SHELL_PAD_OSD (object);

  g_clear_object (&self->pad_device);
  g_ptr_array_unref (self->group_pads);
  g_clear_object (&self->settings);
  g_clear_object (&self->edited_action_settings);
  g_free (self->image_path);

  G_OBJECT_CLASS (shell_pad_osd_parent_class)->finalize (object);
}

static void
shell_pad_osd_class_init (ShellPadOsdClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->finalize = shell_pad_osd_finalize;
  actor_class->destroy = shell_pad_osd_destroy;
  actor_class->captured_event = shell_pad_osd_captured_event;

  /**
   * ShellPadOsd::pad-selected:
   * @self: the #ShellPadOsd
   * @pad: the chosen pad
   */
  pad_osd_signals[PAD_OSD_PAD_SELECTED] =
    g_signal_new ("pad-selected", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, CLUTTER_TYPE_INPUT_DEVICE);

  /**
   * ShellPadOsd::closed:
   * @self: the #ShellPadOsd
   */
  pad_osd_signals[PAD_OSD_CLOSED] =
    g_signal_new ("closed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_pad_osd_init (ShellPadOsd *self)
{
  self->group_pads = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * shell_pad_osd_new:
 * @pad_device: the pad
 * @settings: the pad's settings
 * @image_path: the SVG diagram of the pad
 * @edition_mode: whether pressing a control edits what it does
 * @monitor_index: the monitor to show the help on
 *
 * Shows the help for @pad_device and takes the keyboard and pointer until
 * it is closed.
 *
 * Returns: (transfer none): the help, owned by the UI group
 */
ShellPadOsd *
shell_pad_osd_new (ClutterInputDevice *pad_device,
                   GSettings          *settings,
                   const char         *image_path,
                   gboolean            edition_mode,
                   int                 monitor_index)
{
  ShellGlobal *global = shell_global_get ();
  ShellPadOsd *self;
  ClutterConstraint *constraint;
  ClutterActor *label_box, *button_box;
  g_autoptr (GList) devices = NULL;

  g_return_val_if_fail (CLUTTER_IS_INPUT_DEVICE (pad_device), NULL);
  g_return_val_if_fail (G_IS_SETTINGS (settings), NULL);

  self = g_object_new (SHELL_TYPE_PAD_OSD,
                       "style-class", "pad-osd-window",
                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "reactive", TRUE,
                       NULL);

  self->pad_device = g_object_ref (pad_device);
  g_ptr_array_add (self->group_pads, g_object_ref (pad_device));
  self->settings = g_object_ref (settings);
  self->image_path = g_strdup (image_path);
  self->edition_mode = edition_mode;

  self->seat = clutter_backend_get_default_seat (shell_global_get_clutter_backend (shell_global_get ()));
  g_signal_connect_object (self->seat, "device-added",
                           G_CALLBACK (on_device_added), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->seat, "device-removed",
                           G_CALLBACK (on_device_removed), self, G_CONNECT_SWAPPED);

  devices = clutter_seat_list_devices (self->seat);
  for (GList *l = devices; l; l = l->next)
    {
      ClutterInputDevice *device = l->data;

      if (device != pad_device &&
          clutter_input_device_get_device_type (device) == CLUTTER_PAD_DEVICE &&
          clutter_input_device_is_grouped (pad_device, device))
        g_ptr_array_add (self->group_pads, g_object_ref (device));
    }

  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), CLUTTER_ACTOR (self));

  constraint = shell_monitor_constraint_new ();
  g_object_set (constraint, "index", monitor_index, NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self), constraint);

  self->title_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                  "style-class", "pad-osd-title-box",
                                  "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                  "x-expand", FALSE,
                                  "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                  NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->title_box));

  label_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "style-class", "pad-osd-title-menu-box",
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self->title_box), label_box);

  self->title_label = g_object_new (ST_TYPE_LABEL,
                                    "style", "font-size: larger; font-weight: bold;",
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
  clutter_text_set_ellipsize (CLUTTER_TEXT (st_label_get_clutter_text (self->title_label)),
                              PANGO_ELLIPSIZE_NONE);
  st_label_set_text (self->title_label, clutter_input_device_get_device_name (pad_device));
  clutter_actor_add_child (label_box, CLUTTER_ACTOR (self->title_label));

  self->tip_label = g_object_new (ST_TYPE_LABEL, "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (label_box, CLUTTER_ACTOR (self->tip_label));

  pad_osd_update_pad_chooser (self);

  self->action_editor = g_object_new (PAD_TYPE_ACTION_EDITOR, NULL);
  g_signal_connect_object (self->action_editor, "done",
                           G_CALLBACK (on_editor_done), self, G_CONNECT_SWAPPED);

  self->pad_diagram = pad_diagram_new (image_path,
                                       g_settings_get_boolean (settings, "left-handed"),
                                       CLUTTER_ACTOR (self->action_editor));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->pad_diagram));
  pad_osd_update_action_labels (self);

  button_box = g_object_new (ST_TYPE_WIDGET,
                             "layout-manager", clutter_bin_layout_new (),
                             "x-expand", TRUE,
                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                             "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                             NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), button_box);

  self->edit_button = g_object_new (ST_TYPE_BUTTON,
                                    "label", _("Edit…"),
                                    "style-class", "button",
                                    "can-focus", TRUE,
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
  g_signal_connect_object (self->edit_button, "clicked",
                           G_CALLBACK (on_edit_clicked), self, G_CONNECT_SWAPPED);
  clutter_actor_add_child (button_box, CLUTTER_ACTOR (self->edit_button));

  pad_osd_sync_edition_mode (self);
  self->grab = shell_global_push_modal (global, CLUTTER_ACTOR (self), SHELL_ACTION_MODE_NONE);

  return self;
}

/* ---------------------------------------------------------------------- */
/* ShellPadOsdService                                                     */

struct _ShellPadOsdService
{
  GObject parent_instance;

  GDBusConnection *bus;
  guint registration_id;
  guint owner_id;

  ShellPadOsd *current;
};

G_DEFINE_FINAL_TYPE (ShellPadOsdService, shell_pad_osd_service, G_TYPE_OBJECT)

static void
on_osd_closed (ShellPadOsdService *self)
{
  self->current = NULL;
}

static ClutterActor *
on_show_pad_osd (MetaDisplay        *display,
                 ClutterInputDevice *device,
                 GSettings          *settings,
                 const char         *image_path,
                 gboolean            edition_mode,
                 int                 monitor_index,
                 ShellPadOsdService *self)
{
  self->current = shell_pad_osd_new (device, settings, image_path, edition_mode, monitor_index);
  g_signal_connect_object (self->current, "closed",
                           G_CALLBACK (on_osd_closed), self, G_CONNECT_SWAPPED);

  return CLUTTER_ACTOR (self->current);
}

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat = clutter_backend_get_default_seat (shell_global_get_clutter_backend (shell_global_get ()));
  ClutterInputDevice *pad_device = NULL;
  g_autoptr (GList) devices = NULL;
  const char *device_node;
  gboolean edition_mode;

  if (g_strcmp0 (method_name, "Show") != 0)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_UNKNOWN_METHOD,
                                             "Unknown method %s", method_name);
      return;
    }

  g_variant_get (parameters, "(&ob)", &device_node, &edition_mode);

  devices = clutter_seat_list_devices (seat);
  for (GList *l = devices; l; l = l->next)
    {
      ClutterInputDevice *device = l->data;

      if (g_strcmp0 (device_node, clutter_input_device_get_device_node (device)) == 0 &&
          clutter_input_device_get_device_type (device) == CLUTTER_PAD_DEVICE)
        pad_device = device;
    }

  if (!pad_device)
    {
      g_dbus_method_invocation_return_error_literal (invocation, G_IO_ERROR,
                                                     G_IO_ERROR_CANCELLED,
                                                     "Invalid params");
      return;
    }

  meta_display_request_pad_osd (shell_global_get_display (global), pad_device, edition_mode);
  g_dbus_method_invocation_return_value (invocation, NULL);
}

static const GDBusInterfaceVTable pad_osd_vtable = {
  .method_call = handle_method_call,
};

static void
shell_pad_osd_service_dispose (GObject *object)
{
  ShellPadOsdService *self = SHELL_PAD_OSD_SERVICE (object);

  if (self->registration_id)
    g_dbus_connection_unregister_object (self->bus, self->registration_id);
  self->registration_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_object (&self->bus);

  G_OBJECT_CLASS (shell_pad_osd_service_parent_class)->dispose (object);
}

static void
shell_pad_osd_service_class_init (ShellPadOsdServiceClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_pad_osd_service_dispose;
}

static void
shell_pad_osd_service_init (ShellPadOsdService *self)
{
  ShellGlobal *global = shell_global_get ();
  g_autoptr (GError) error = NULL;

  g_signal_connect_object (shell_global_get_display (global), "show-pad-osd",
                           G_CALLBACK (on_show_pad_osd), self, 0);

  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Pad OSD service: no session bus: %s", error->message);
      return;
    }

  self->registration_id =
    g_dbus_connection_register_object (self->bus, PAD_OSD_OBJECT_PATH,
                                       shell_util_lookup_dbus_interface (PAD_OSD_BUS_NAME),
                                       &pad_osd_vtable, self, NULL, &error);
  if (!self->registration_id)
    g_warning ("Pad OSD service: %s", error->message);

  self->owner_id = g_bus_own_name_on_connection (self->bus, PAD_OSD_BUS_NAME,
                                                 G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                 NULL, NULL, NULL, NULL);
}

/**
 * shell_pad_osd_service_get_default:
 *
 * Shows the pad help when the compositor asks for it, and answers
 * io.github.bagel55.Nitronic.Shell.Wacom.PadOsd on the session bus.
 *
 * Returns: (transfer none): the service
 */
ShellPadOsdService *
shell_pad_osd_service_get_default (void)
{
  static ShellPadOsdService *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_PAD_OSD_SERVICE, NULL);

  return instance;
}
