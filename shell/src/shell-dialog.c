/*
 * The dialog box shared by modal dialogs and the in-window dialogs (app not
 * responding, shortcut inhibition, keyboard a11y): content area, a row of
 * buttons, default button on Enter and per-button keys. Also the content
 * widgets dialogs are built from: message (title + description), list
 * section and list item. Replaces js/ui/dialog.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include <clutter/clutter-pango.h>

#include "shell-dialog.h"
#include "shell-global.h"

/* Dialog */

typedef struct
{
  ShellDialogAction action;
  gpointer user_data;
  GDestroyNotify destroy;
} ButtonAction;

struct _ShellDialog
{
  StWidget parent_instance;

  ClutterActor *dialog;
  StBoxLayout *content_layout;
  StWidget *button_layout;
  ClutterActor *initial_key_focus;
  GHashTable *button_keys;   /* keysym → StButton */
  guint pressed_key;
};

G_DEFINE_FINAL_TYPE (ShellDialog, shell_dialog, ST_TYPE_WIDGET)

enum { PROP_0, PROP_CONTENT_LAYOUT, PROP_BUTTON_LAYOUT, PROP_INITIAL_KEY_FOCUS, N_PROPS };
static GParamSpec *props[N_PROPS];

static GQuark action_quark;

static void
button_action_free (gpointer data)
{
  ButtonAction *a = data;
  if (a->destroy)
    a->destroy (a->user_data);
  g_free (a);
}

static void
run_button_action (StButton *button)
{
  ButtonAction *a = g_object_get_qdata (G_OBJECT (button), action_quark);
  if (a && a->action)
    a->action (a->user_data);
}

static gboolean
on_key_press (ClutterKeyController *controller, ShellDialog *self)
{
  uint32_t symbol = 0;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  self->pressed_key = symbol;
  return CLUTTER_EVENT_PROPAGATE;
}

static gboolean
on_key_release (ClutterKeyController *controller, ShellDialog *self)
{
  guint pressed = self->pressed_key;
  uint32_t symbol = 0;
  StButton *button;

  self->pressed_key = 0;
  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (symbol != pressed)
    return CLUTTER_EVENT_PROPAGATE;

  button = g_hash_table_lookup (self->button_keys, GUINT_TO_POINTER (symbol));
  if (!button || !clutter_actor_get_reactive (CLUTTER_ACTOR (button)))
    return CLUTTER_EVENT_PROPAGATE;

  run_button_action (button);
  return CLUTTER_EVENT_STOP;
}

static void
on_initial_focus_destroy (ClutterActor *actor, ShellDialog *self)
{
  self->initial_key_focus = NULL;
}

static void
set_initial_key_focus (ShellDialog *self, ClutterActor *actor)
{
  if (self->initial_key_focus)
    g_signal_handlers_disconnect_by_func (self->initial_key_focus, on_initial_focus_destroy, self);
  self->initial_key_focus = actor;
  g_signal_connect (actor, "destroy", G_CALLBACK (on_initial_focus_destroy), self);
}

/**
 * shell_dialog_get_initial_key_focus:
 * @self: a #ShellDialog
 *
 * Returns: (transfer none): the default button, else the first, else @self
 */
ClutterActor *
shell_dialog_get_initial_key_focus (ShellDialog *self)
{
  return self->initial_key_focus ? self->initial_key_focus : CLUTTER_ACTOR (self);
}

/**
 * shell_dialog_get_content_layout:
 * @self: a #ShellDialog
 *
 * Returns: (transfer none): the box dialogs put their content in
 */
StBoxLayout *
shell_dialog_get_content_layout (ShellDialog *self)
{
  return self->content_layout;
}

/**
 * shell_dialog_get_button_layout:
 * @self: a #ShellDialog
 *
 * Returns: (transfer none): the button row
 */
StWidget *
shell_dialog_get_button_layout (ShellDialog *self)
{
  return self->button_layout;
}

/**
 * shell_dialog_get_box:
 * @self: a #ShellDialog
 *
 * Returns: (transfer none): the visible dialog box (for animating it)
 */
ClutterActor *
shell_dialog_get_box (ShellDialog *self)
{
  return self->dialog;
}

static void
on_button_clicked (StButton *button, int clicked_button, gpointer data)
{
  run_button_action (button);
}

static void
on_button_destroy (ClutterActor *button, ShellDialog *self)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->button_keys);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    if (value == button)
      g_hash_table_iter_remove (&iter);
}

/**
 * shell_dialog_add_button:
 * @self: a #ShellDialog
 * @label: button label (with mnemonic underscores like St.Button)
 * @action: (scope notified) (closure user_data) (destroy destroy) (nullable): run on click or key
 * @user_data: (nullable): data for @action
 * @destroy: (nullable): frees @user_data
 * @key: keysym that activates the button, or 0 (default buttons take Enter)
 * @is_default: whether this is the default button
 *
 * Returns: (transfer none): the new button
 */
StButton *
shell_dialog_add_button (ShellDialog       *self,
                         const char        *label,
                         ShellDialogAction  action,
                         gpointer           user_data,
                         GDestroyNotify     destroy,
                         guint              key,
                         gboolean           is_default)
{
  ButtonAction *a;
  StButton *button;

  button = g_object_new (ST_TYPE_BUTTON,
                         "style-class", "modal-dialog-button",
                         "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                         "reactive", TRUE,
                         "can-focus", TRUE,
                         "x-expand", TRUE,
                         "y-expand", TRUE,
                         "label", label,
                         NULL);

  a = g_new0 (ButtonAction, 1);
  a->action = action;
  a->user_data = user_data;
  a->destroy = destroy;
  g_object_set_qdata_full (G_OBJECT (button), action_quark, a, button_action_free);
  g_signal_connect (button, "clicked", G_CALLBACK (on_button_clicked), NULL);
  g_signal_connect (button, "destroy", G_CALLBACK (on_button_destroy), self);

  if (is_default)
    st_widget_add_style_pseudo_class (ST_WIDGET (button), "default");

  if (self->initial_key_focus == NULL || is_default)
    set_initial_key_focus (self, CLUTTER_ACTOR (button));

  if (key)
    {
      g_hash_table_insert (self->button_keys, GUINT_TO_POINTER (key), button);
    }
  else if (is_default)
    {
      g_hash_table_insert (self->button_keys, GUINT_TO_POINTER (CLUTTER_KEY_Return), button);
      g_hash_table_insert (self->button_keys, GUINT_TO_POINTER (CLUTTER_KEY_KP_Enter), button);
      g_hash_table_insert (self->button_keys, GUINT_TO_POINTER (CLUTTER_KEY_ISO_Enter), button);
    }

  clutter_actor_add_child (CLUTTER_ACTOR (self->button_layout), CLUTTER_ACTOR (button));
  return button;
}

/**
 * shell_dialog_clear_buttons:
 * @self: a #ShellDialog
 */
void
shell_dialog_clear_buttons (ShellDialog *self)
{
  clutter_actor_destroy_all_children (CLUTTER_ACTOR (self->button_layout));
  g_hash_table_remove_all (self->button_keys);
}

/**
 * shell_dialog_make_inactive:
 * @self: a #ShellDialog
 *
 * Makes every button insensitive to input.
 */
void
shell_dialog_make_inactive (ShellDialog *self)
{
  ClutterActor *child;

  if (!self->button_layout)
    return;
  for (child = clutter_actor_get_first_child (CLUTTER_ACTOR (self->button_layout));
       child; child = clutter_actor_get_next_sibling (child))
    clutter_actor_set_reactive (child, FALSE);
}

static void
shell_dialog_destroy (ClutterActor *actor)
{
  ShellDialog *self = SHELL_DIALOG (actor);

  shell_dialog_make_inactive (self);
  if (self->initial_key_focus)
    {
      g_signal_handlers_disconnect_by_func (self->initial_key_focus, on_initial_focus_destroy, self);
      self->initial_key_focus = NULL;
    }
  if (self->button_layout)
    {
      ClutterActor *child;
      for (child = clutter_actor_get_first_child (CLUTTER_ACTOR (self->button_layout));
           child; child = clutter_actor_get_next_sibling (child))
        g_signal_handlers_disconnect_by_func (child, on_button_destroy, self);
    }
  g_clear_pointer (&self->button_keys, g_hash_table_unref);
  self->button_layout = NULL;
  self->content_layout = NULL;

  CLUTTER_ACTOR_CLASS (shell_dialog_parent_class)->destroy (actor);
}

static void
shell_dialog_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellDialog *self = SHELL_DIALOG (object);

  switch (prop_id)
    {
    case PROP_CONTENT_LAYOUT:
      g_value_set_object (value, self->content_layout);
      break;
    case PROP_BUTTON_LAYOUT:
      g_value_set_object (value, self->button_layout);
      break;
    case PROP_INITIAL_KEY_FOCUS:
      g_value_set_object (value, shell_dialog_get_initial_key_focus (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_dialog_class_init (ShellDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_dialog_get_property;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_dialog_destroy;

  action_quark = g_quark_from_static_string ("shell-dialog-button-action");

  props[PROP_CONTENT_LAYOUT] = g_param_spec_object ("content-layout", NULL, NULL, ST_TYPE_BOX_LAYOUT,
                                                    G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_BUTTON_LAYOUT] = g_param_spec_object ("button-layout", NULL, NULL, ST_TYPE_WIDGET,
                                                   G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_INITIAL_KEY_FOCUS] = g_param_spec_object ("initial-key-focus", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_dialog_init (ShellDialog *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterLayoutManager *box;
  ClutterAction *keys;

  self->button_keys = g_hash_table_new (NULL, NULL);

  clutter_actor_set_layout_manager (actor, clutter_bin_layout_new ());
  clutter_actor_set_reactive (actor, TRUE);

  self->dialog = g_object_new (ST_TYPE_BOX_LAYOUT,
                               "style-class", "modal-dialog",
                               "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                               "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                               NULL);
  /* Fixed width, grows vertically: height-for-width so wrapped labels size right */
  clutter_actor_set_request_mode (self->dialog, CLUTTER_REQUEST_HEIGHT_FOR_WIDTH);
  clutter_actor_set_offscreen_redirect (self->dialog, CLUTTER_OFFSCREEN_REDIRECT_ALWAYS);

  self->content_layout = g_object_new (ST_TYPE_BOX_LAYOUT,
                                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                       "style-class", "modal-dialog-content-box",
                                       "y-expand", TRUE,
                                       NULL);
  clutter_actor_add_child (self->dialog, CLUTTER_ACTOR (self->content_layout));

  box = clutter_box_layout_new ();
  clutter_box_layout_set_spacing (CLUTTER_BOX_LAYOUT (box), 12);
  clutter_box_layout_set_homogeneous (CLUTTER_BOX_LAYOUT (box), TRUE);
  self->button_layout = g_object_new (ST_TYPE_WIDGET,
                                      "style-class", "modal-dialog-button-box",
                                      "layout-manager", box,
                                      NULL);
  clutter_actor_add_child (self->dialog, CLUTTER_ACTOR (self->button_layout));

  clutter_actor_add_child (actor, self->dialog);

  keys = clutter_key_controller_new (NULL);
  g_signal_connect (keys, "key-press", G_CALLBACK (on_key_press), self);
  g_signal_connect (keys, "key-release", G_CALLBACK (on_key_release), self);
  clutter_actor_add_action (actor, keys);
}

/**
 * shell_dialog_new:
 * @parent_actor: actor the dialog adds itself to
 * @style_class: (nullable): extra style class for the dialog box
 *
 * Returns: (transfer none): a new #ShellDialog, owned by @parent_actor
 */
ShellDialog *
shell_dialog_new (ClutterActor *parent_actor,
                  const char   *style_class)
{
  ShellDialog *self = g_object_new (SHELL_TYPE_DIALOG, NULL);

  if (style_class)
    st_widget_add_style_class_name (ST_WIDGET (self->dialog), style_class);
  clutter_actor_add_child (parent_actor, CLUTTER_ACTOR (self));
  return self;
}

/* Helpers for the content widgets */

static StLabel *
wrapping_label (const char *style_class)
{
  StLabel *label = g_object_new (ST_TYPE_LABEL, "style-class", style_class, NULL);
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (label));

  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (text, TRUE);
  return label;
}

static void
set_label (StLabel *label, char **field, const char *text)
{
  g_free (*field);
  *field = g_strdup (text);
  st_label_set_text (label, text ? text : "");
  if (text != NULL)
    clutter_actor_show (CLUTTER_ACTOR (label));
  else
    clutter_actor_hide (CLUTTER_ACTOR (label));
}

/* MessageDialogContent: title and description */

struct _ShellMessageDialogContent
{
  StBoxLayout parent_instance;
  StLabel *title_label, *description_label;
  char *title, *description;
  guint lightweight_later;
};

G_DEFINE_FINAL_TYPE (ShellMessageDialogContent, shell_message_dialog_content, ST_TYPE_BOX_LAYOUT)

enum { MPROP_0, MPROP_TITLE, MPROP_DESCRIPTION, N_MPROPS };
static GParamSpec *mprops[N_MPROPS];

static MetaLaters *
get_laters (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  return meta_compositor_get_laters (meta_display_get_compositor (display));
}

static gboolean
make_title_lightweight (gpointer data)
{
  ShellMessageDialogContent *self = data;

  self->lightweight_later = 0;
  st_widget_add_style_class_name (ST_WIDGET (self->title_label), "lightweight");
  return G_SOURCE_REMOVE;
}

/* A title too wide for the dialog switches to the smaller "lightweight" style */
static void
update_title_style (ShellMessageDialogContent *self)
{
  float nat;

  if (!self->title_label || !clutter_actor_is_mapped (CLUTTER_ACTOR (self->title_label)))
    return;

  st_widget_ensure_style (ST_WIDGET (self->title_label));
  clutter_actor_get_preferred_width (CLUTTER_ACTOR (self->title_label), -1, NULL, &nat);
  if (nat > clutter_actor_get_width (CLUTTER_ACTOR (self)) && !self->lightweight_later)
    self->lightweight_later = meta_laters_add (get_laters (), META_LATER_BEFORE_REDRAW,
                                               make_title_lightweight, self, NULL);
}

static void
on_size_changed (GObject *object, GParamSpec *pspec, gpointer data)
{
  update_title_style (SHELL_MESSAGE_DIALOG_CONTENT (object));
}

static void
shell_message_dialog_content_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellMessageDialogContent *self = SHELL_MESSAGE_DIALOG_CONTENT (object);

  switch (prop_id)
    {
    case MPROP_TITLE:
      if (g_strcmp0 (self->title, g_value_get_string (value)) == 0)
        return;
      set_label (self->title_label, &self->title, g_value_get_string (value));
      st_widget_remove_style_class_name (ST_WIDGET (self->title_label), "lightweight");
      update_title_style (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    case MPROP_DESCRIPTION:
      if (g_strcmp0 (self->description, g_value_get_string (value)) == 0)
        return;
      set_label (self->description_label, &self->description, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_dialog_content_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellMessageDialogContent *self = SHELL_MESSAGE_DIALOG_CONTENT (object);

  switch (prop_id)
    {
    case MPROP_TITLE:
      g_value_set_string (value, self->title);
      break;
    case MPROP_DESCRIPTION:
      g_value_set_string (value, self->description);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_dialog_content_destroy (ClutterActor *actor)
{
  ShellMessageDialogContent *self = SHELL_MESSAGE_DIALOG_CONTENT (actor);

  if (self->lightweight_later)
    {
      meta_laters_remove (get_laters (), self->lightweight_later);
      self->lightweight_later = 0;
    }
  self->title_label = NULL;
  self->description_label = NULL;

  CLUTTER_ACTOR_CLASS (shell_message_dialog_content_parent_class)->destroy (actor);
}

static void
shell_message_dialog_content_finalize (GObject *object)
{
  ShellMessageDialogContent *self = SHELL_MESSAGE_DIALOG_CONTENT (object);

  g_free (self->title);
  g_free (self->description);
  G_OBJECT_CLASS (shell_message_dialog_content_parent_class)->finalize (object);
}

static void
shell_message_dialog_content_constructed (GObject *object)
{
  G_OBJECT_CLASS (shell_message_dialog_content_parent_class)->constructed (object);
  /* StBoxLayout's layout manager exists only now */
  st_box_layout_set_orientation (ST_BOX_LAYOUT (object), CLUTTER_ORIENTATION_VERTICAL);
}

static void
shell_message_dialog_content_class_init (ShellMessageDialogContentClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_message_dialog_content_set_property;
  object_class->constructed = shell_message_dialog_content_constructed;
  object_class->get_property = shell_message_dialog_content_get_property;
  object_class->finalize = shell_message_dialog_content_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_message_dialog_content_destroy;

  mprops[MPROP_TITLE] = g_param_spec_string ("title", NULL, NULL, NULL,
                                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  mprops[MPROP_DESCRIPTION] = g_param_spec_string ("description", NULL, NULL, NULL,
                                                   G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_MPROPS, mprops);
}

static void
shell_message_dialog_content_init (ShellMessageDialogContent *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  st_widget_set_style_class_name (ST_WIDGET (self), "message-dialog-content");
  clutter_actor_set_x_expand (actor, TRUE);

  self->title_label = wrapping_label ("message-dialog-title");
  self->description_label = wrapping_label ("message-dialog-description");
  clutter_actor_hide (CLUTTER_ACTOR (self->title_label));
  clutter_actor_hide (CLUTTER_ACTOR (self->description_label));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->title_label));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->description_label));

  g_signal_connect (self, "notify::size", G_CALLBACK (on_size_changed), NULL);
}

/* ListSection: a titled, scrollable list */

struct _ShellListSection
{
  StBoxLayout parent_instance;
  StLabel *title_label;
  StBoxLayout *list;
  char *title;
};

G_DEFINE_FINAL_TYPE (ShellListSection, shell_list_section, ST_TYPE_BOX_LAYOUT)

enum { LPROP_0, LPROP_TITLE, LPROP_LIST, N_LPROPS };
static GParamSpec *lprops[N_LPROPS];

/**
 * shell_list_section_get_list:
 * @self: a #ShellListSection
 *
 * Returns: (transfer none): the box list items go in
 */
StBoxLayout *
shell_list_section_get_list (ShellListSection *self)
{
  return self->list;
}

static void
shell_list_section_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellListSection *self = SHELL_LIST_SECTION (object);

  switch (prop_id)
    {
    case LPROP_TITLE:
      if (g_strcmp0 (self->title, g_value_get_string (value)) == 0)
        return;
      set_label (self->title_label, &self->title, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_list_section_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellListSection *self = SHELL_LIST_SECTION (object);

  switch (prop_id)
    {
    case LPROP_TITLE:
      g_value_set_string (value, self->title);
      break;
    case LPROP_LIST:
      g_value_set_object (value, self->list);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_list_section_finalize (GObject *object)
{
  g_free (SHELL_LIST_SECTION (object)->title);
  G_OBJECT_CLASS (shell_list_section_parent_class)->finalize (object);
}

static void
shell_list_section_constructed (GObject *object)
{
  G_OBJECT_CLASS (shell_list_section_parent_class)->constructed (object);
  /* StBoxLayout's layout manager exists only now */
  st_box_layout_set_orientation (ST_BOX_LAYOUT (object), CLUTTER_ORIENTATION_VERTICAL);
}

static void
shell_list_section_class_init (ShellListSectionClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_list_section_set_property;
  object_class->constructed = shell_list_section_constructed;
  object_class->get_property = shell_list_section_get_property;
  object_class->finalize = shell_list_section_finalize;

  lprops[LPROP_TITLE] = g_param_spec_string ("title", NULL, NULL, NULL,
                                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  lprops[LPROP_LIST] = g_param_spec_object ("list", NULL, NULL, ST_TYPE_BOX_LAYOUT,
                                            G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_LPROPS, lprops);
}

static void
shell_list_section_init (ShellListSection *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  StScrollView *scroll;

  st_widget_set_style_class_name (ST_WIDGET (self), "dialog-list");
  clutter_actor_set_x_expand (actor, TRUE);

  self->title_label = wrapping_label ("dialog-list-title");
  clutter_actor_hide (CLUTTER_ACTOR (self->title_label));

  self->list = g_object_new (ST_TYPE_BOX_LAYOUT,
                             "style-class", "dialog-list-box",
                             "orientation", CLUTTER_ORIENTATION_VERTICAL,
                             NULL);
  scroll = g_object_new (ST_TYPE_SCROLL_VIEW,
                         "style-class", "dialog-list-scrollview",
                         "child", self->list,
                         NULL);

  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (self->title_label));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->title_label));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (scroll));
}

/* ListSectionItem: icon, title and description */

struct _ShellListSectionItem
{
  StBoxLayout parent_instance;
  StBin *icon_bin;
  StLabel *title_label, *description_label;
  char *title, *description;
};

G_DEFINE_FINAL_TYPE (ShellListSectionItem, shell_list_section_item, ST_TYPE_BOX_LAYOUT)

enum { IPROP_0, IPROP_ICON_ACTOR, IPROP_TITLE, IPROP_DESCRIPTION, N_IPROPS };
static GParamSpec *iprops[N_IPROPS];

static void
shell_list_section_item_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellListSectionItem *self = SHELL_LIST_SECTION_ITEM (object);

  switch (prop_id)
    {
    case IPROP_ICON_ACTOR:
      if (st_bin_get_child (self->icon_bin) == g_value_get_object (value))
        return;
      st_bin_set_child (self->icon_bin, g_value_get_object (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    case IPROP_TITLE:
      if (g_strcmp0 (self->title, g_value_get_string (value)) == 0)
        return;
      set_label (self->title_label, &self->title, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    case IPROP_DESCRIPTION:
      if (g_strcmp0 (self->description, g_value_get_string (value)) == 0)
        return;
      set_label (self->description_label, &self->description, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_list_section_item_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellListSectionItem *self = SHELL_LIST_SECTION_ITEM (object);

  switch (prop_id)
    {
    case IPROP_ICON_ACTOR:
      g_value_set_object (value, st_bin_get_child (self->icon_bin));
      break;
    case IPROP_TITLE:
      g_value_set_string (value, self->title);
      break;
    case IPROP_DESCRIPTION:
      g_value_set_string (value, self->description);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_list_section_item_finalize (GObject *object)
{
  ShellListSectionItem *self = SHELL_LIST_SECTION_ITEM (object);

  g_free (self->title);
  g_free (self->description);
  G_OBJECT_CLASS (shell_list_section_item_parent_class)->finalize (object);
}

static void
shell_list_section_item_class_init (ShellListSectionItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_list_section_item_set_property;
  object_class->get_property = shell_list_section_item_get_property;
  object_class->finalize = shell_list_section_item_finalize;

  iprops[IPROP_ICON_ACTOR] = g_param_spec_object ("icon-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                  G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  iprops[IPROP_TITLE] = g_param_spec_string ("title", NULL, NULL, NULL,
                                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  iprops[IPROP_DESCRIPTION] = g_param_spec_string ("description", NULL, NULL, NULL,
                                                   G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_IPROPS, iprops);
}

static void
shell_list_section_item_init (ShellListSectionItem *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *text_layout;

  st_widget_set_style_class_name (ST_WIDGET (self), "dialog-list-item");

  self->icon_bin = g_object_new (ST_TYPE_BIN, NULL);
  text_layout = g_object_new (ST_TYPE_BOX_LAYOUT,
                              "orientation", CLUTTER_ORIENTATION_VERTICAL,
                              "y-expand", TRUE,
                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  self->title_label = g_object_new (ST_TYPE_LABEL, "style-class", "dialog-list-item-title", NULL);
  self->description_label = g_object_new (ST_TYPE_LABEL,
                                          "style-class", "dialog-list-item-title-description", NULL);
  clutter_actor_hide (CLUTTER_ACTOR (self->title_label));
  clutter_actor_hide (CLUTTER_ACTOR (self->description_label));
  clutter_actor_add_child (text_layout, CLUTTER_ACTOR (self->title_label));
  clutter_actor_add_child (text_layout, CLUTTER_ACTOR (self->description_label));

  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (self->title_label));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->icon_bin));
  clutter_actor_add_child (actor, text_layout);
}
