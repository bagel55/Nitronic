/*
 * The pieces of the authentication prompt: the choice list, the QR code
 * and web login dialog, the login options menu button and the
 * "Session Already Running" dialog. Replaces js/gdm/authList.js,
 * webLogin.js, authMenuButton.js, conflictingSessionDialog.js and
 * js/ui/qrCode.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <gnome-qr/gnome-qr.h>
#include <meta/compositor.h>
#include <meta/meta-later.h>

#include "shell-auth-prompt.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-popup-menu.h"
#include "shell-spinner.h"

#define SCROLL_ANIMATION_TIME 500

static ClutterActor *
ui_group (void)
{
  return shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
}

static ClutterActor *
new_label (const char *text,
           const char *style_class)
{
  return g_object_new (ST_TYPE_LABEL, "text", text, "style-class", style_class, NULL);
}

static void
label_set_wrap (ClutterActor *label)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (label)));

  clutter_text_set_line_wrap (text, TRUE);
  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
}

static void
scroll_to_actor (StScrollView *view,
                 ClutterActor *actor)
{
  StAdjustment *adjustment = st_scroll_view_get_vadjustment (view);
  ClutterActorBox box;
  double step, page;

  clutter_actor_get_allocation_box (actor, &box);
  g_object_get (adjustment, "step-increment", &step, "page-size", &page, NULL);
  shell_ease_adjustment (adjustment, (box.y1 + step / 2.0) - page / 2.0,
                         SCROLL_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD);
}

/* Moves focus into the first item, retrying before the next redraw when
 * the items aren't focusable yet */
static gboolean move_focus_to_items_later (gpointer data);

static void
move_focus_to_items (StWidget *widget,
                     guint     n_items)
{
  ClutterActor *stage;

  if (n_items == 0)
    return;

  stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  if (clutter_stage_get_key_focus (CLUTTER_STAGE (stage)) != CLUTTER_ACTOR (widget))
    return;

  if (!st_widget_navigate_focus (widget, NULL, ST_DIR_TAB_FORWARD, FALSE))
    {
      MetaLaters *laters = meta_compositor_get_laters (shell_global_get_compositor (shell_global_get ()));

      meta_laters_add (laters, META_LATER_BEFORE_REDRAW, move_focus_to_items_later,
                       g_object_ref (widget), g_object_unref);
    }
}

/* Choice list */

#define SHELL_TYPE_AUTH_LIST_ITEM (shell_auth_list_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellAuthListItem, shell_auth_list_item, SHELL, AUTH_LIST_ITEM, StButton)

struct _ShellAuthListItem
{
  StButton parent_instance;
  char *key;
  gboolean compact;
  ShellPopupMenu *icon_popup;
  ShellPopupMenuManager *icon_menu_manager;
};

G_DEFINE_FINAL_TYPE (ShellAuthListItem, shell_auth_list_item, ST_TYPE_BUTTON)

static void
auth_list_item_set_selected (ShellAuthListItem *self,
                             gboolean           selected)
{
  if (selected)
    {
      st_widget_add_style_pseudo_class (ST_WIDGET (self), "selected");
      clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));
    }
  else
    {
      st_widget_remove_style_pseudo_class (ST_WIDGET (self), "selected");
    }
}

static void
on_item_hover (ShellAuthListItem *self)
{
  auth_list_item_set_selected (self, st_widget_get_hover (ST_WIDGET (self)));
}

static void
shell_auth_list_item_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_auth_list_item_parent_class)->key_focus_in (actor);
  auth_list_item_set_selected (SHELL_AUTH_LIST_ITEM (actor), TRUE);
}

static void
shell_auth_list_item_key_focus_out (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_auth_list_item_parent_class)->key_focus_out (actor);
  auth_list_item_set_selected (SHELL_AUTH_LIST_ITEM (actor), FALSE);
}

static void
shell_auth_list_item_dispose (GObject *object)
{
  ShellAuthListItem *self = SHELL_AUTH_LIST_ITEM (object);

  if (self->icon_popup)
    shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (self->icon_popup));
  g_clear_object (&self->icon_popup);
  g_clear_object (&self->icon_menu_manager);

  G_OBJECT_CLASS (shell_auth_list_item_parent_class)->dispose (object);
}

static void
shell_auth_list_item_finalize (GObject *object)
{
  g_free (SHELL_AUTH_LIST_ITEM (object)->key);
  G_OBJECT_CLASS (shell_auth_list_item_parent_class)->finalize (object);
}

static void
shell_auth_list_item_class_init (ShellAuthListItemClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = shell_auth_list_item_dispose;
  G_OBJECT_CLASS (klass)->finalize = shell_auth_list_item_finalize;
  actor_class->key_focus_in = shell_auth_list_item_key_focus_in;
  actor_class->key_focus_out = shell_auth_list_item_key_focus_out;
}

static void
shell_auth_list_item_init (ShellAuthListItem *self)
{
}

static void
on_icon_clicked (StButton          *icon,
                 int                button,
                 ShellAuthListItem *self)
{
  shell_popup_menu_base_toggle (SHELL_POPUP_MENU_BASE (self->icon_popup));
}

/* An icon with a popup explaining it (e.g. the certificate's organization) */
static ClutterActor *
item_icon_new (ShellAuthListItem *self,
               const char        *icon_name,
               const char        *title,
               const char        *subtitle)
{
  ClutterActor *icon = g_object_new (ST_TYPE_BUTTON,
                                     "style-class", "login-dialog-item-icon",
                                     "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                     "icon-name", icon_name,
                                     NULL);
  ShellPopupMenuBase *menu;
  ClutterActor *labels, *item;

  self->icon_popup = g_object_ref_sink (shell_popup_menu_new (icon, 0.5f, ST_SIDE_TOP));
  menu = SHELL_POPUP_MENU_BASE (self->icon_popup);
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_box (menu)),
                                  "login-dialog-item-icon-popup-box");
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_actor (menu)),
                                  "login-dialog-item-icon-popup");

  labels = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                         "style-class", "login-dialog-item-icon-popup-labels", NULL);
  clutter_actor_add_child (labels, g_object_new (ST_TYPE_LABEL, "text", title, NULL));
  clutter_actor_add_child (labels, g_object_new (ST_TYPE_LABEL, "text", subtitle, NULL));

  item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM, "interactive", FALSE,
                       "can-focus", FALSE, NULL);
  clutter_actor_add_child (item, labels);
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (item), -1);

  clutter_actor_hide (shell_popup_menu_base_get_actor (menu));
  clutter_actor_add_child (ui_group (), shell_popup_menu_base_get_actor (menu));

  self->icon_menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_NONE);
  shell_popup_menu_manager_add_menu (self->icon_menu_manager, menu, -1);

  g_signal_connect_object (icon, "clicked", G_CALLBACK (on_icon_clicked), self, 0);
  return icon;
}

static ClutterActor *
auth_list_label (const char *text,
                 const char *style_class)
{
  ClutterActor *label = g_object_new (ST_TYPE_LABEL, "text", text, "style-class", style_class,
                                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER, "x-expand", TRUE,
                                      NULL);

  clutter_text_set_ellipsize (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (label))),
                              PANGO_ELLIPSIZE_END);
  return label;
}

static ShellAuthListItem *
auth_list_item_new (const char *key,
                    JsonObject *content)
{
  const char *title = shell_auth_mechanism_get_string (content, "title");
  const char *subtitle = shell_auth_mechanism_get_string (content, "subtitle");
  const char *icon_name = shell_auth_mechanism_get_string (content, "iconName");
  const char *icon_title = shell_auth_mechanism_get_string (content, "iconTitle");
  const char *icon_subtitle = shell_auth_mechanism_get_string (content, "iconSubtitle");
  g_autoptr (GPtrArray) parts = g_ptr_array_new ();
  g_autofree char *accessible = NULL;
  ShellAuthListItem *self;
  ClutterActor *container, *label_box;

  for (const char **p = (const char *[]) { title, subtitle, icon_title, icon_subtitle }, **e = p + 4; p < e; p++)
    if (*p && **p)
      g_ptr_array_add (parts, (gpointer) *p);
  g_ptr_array_add (parts, NULL);
  accessible = g_strjoinv (", ", (char **) parts->pdata);

  self = g_object_new (SHELL_TYPE_AUTH_LIST_ITEM,
                       "style-class", "login-dialog-auth-list-item",
                       "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                       "can-focus", TRUE,
                       "reactive", TRUE,
                       "accessible-name", accessible,
                       NULL);
  self->key = g_strdup (key);

  container = g_object_new (ST_TYPE_WIDGET, "layout-manager", clutter_bin_layout_new (),
                            "x-expand", TRUE, NULL);
  label_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER, "x-expand", TRUE, NULL);
  clutter_actor_add_child (container, label_box);

  if (title && *title)
    clutter_actor_add_child (label_box, auth_list_label (title, "login-dialog-auth-list-item-title"));
  if (subtitle && *subtitle)
    clutter_actor_add_child (label_box, auth_list_label (subtitle, "login-dialog-auth-list-item-subtitle"));

  if (icon_name && icon_title && icon_subtitle)
    {
      ClutterActor *icon = item_icon_new (self, icon_name, icon_title, icon_subtitle);
      ClutterConstraint *align_y;
      graphene_point_t pivot = GRAPHENE_POINT_INIT (0.0f, 0.35f);

      clutter_actor_add_constraint (icon, clutter_align_constraint_new (container, CLUTTER_ALIGN_X_AXIS, 0.5f));
      align_y = clutter_align_constraint_new (container, CLUTTER_ALIGN_Y_AXIS, 0.0f);
      clutter_align_constraint_set_pivot_point (CLUTTER_ALIGN_CONSTRAINT (align_y), &pivot);
      clutter_actor_add_constraint (icon, align_y);
      clutter_actor_add_child (container, icon);
    }

  self->compact = !(subtitle && *subtitle) && !icon_name;
  st_bin_set_child (ST_BIN (self), container);

  g_signal_connect (self, "notify::hover", G_CALLBACK (on_item_hover), NULL);
  return self;
}

struct _ShellAuthList
{
  StBoxLayout parent_instance;
  ClutterActor *box;
  StScrollView *scroll_view;
  GHashTable *items;   /* key -> item */
};

G_DEFINE_FINAL_TYPE (ShellAuthList, shell_auth_list, ST_TYPE_BOX_LAYOUT)

enum { LIST_ACTIVATE, N_LIST_SIGNALS };
static guint list_signals[N_LIST_SIGNALS];

static gboolean
move_focus_to_items_later (gpointer data)
{
  if (SHELL_IS_AUTH_LIST (data))
    move_focus_to_items (data, shell_auth_list_get_n_items (data));
  else
    move_focus_to_items (data, 1);
  return G_SOURCE_REMOVE;
}

static void
update_items_layout (ShellAuthList *self)
{
  gboolean compact = TRUE;

  for (ClutterActor *c = clutter_actor_get_first_child (self->box); c;
       c = clutter_actor_get_next_sibling (c))
    compact &= SHELL_AUTH_LIST_ITEM (c)->compact;

  for (ClutterActor *c = clutter_actor_get_first_child (self->box); c;
       c = clutter_actor_get_next_sibling (c))
    {
      if (compact)
        st_widget_add_style_class_name (ST_WIDGET (c), "compact");
      else
        st_widget_remove_style_class_name (ST_WIDGET (c), "compact");
    }
}

static void
on_list_key_focus_in (ShellAuthList *self)
{
  move_focus_to_items (ST_WIDGET (self), shell_auth_list_get_n_items (self));
}

static void
shell_auth_list_dispose (GObject *object)
{
  g_clear_pointer (&SHELL_AUTH_LIST (object)->items, g_hash_table_unref);
  G_OBJECT_CLASS (shell_auth_list_parent_class)->dispose (object);
}

static void
shell_auth_list_class_init (ShellAuthListClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_auth_list_dispose;

  list_signals[LIST_ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
shell_auth_list_init (ShellAuthList *self)
{
  self->items = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}

ShellAuthList *
shell_auth_list_new (void)
{
  ShellAuthList *self = g_object_new (SHELL_TYPE_AUTH_LIST,
                                      "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                      "style-class", "login-dialog-auth-list-layout",
                                      "x-expand", TRUE,
                                      NULL);

  self->box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "style-class", "login-dialog-auth-list",
                            "pseudo-class", "expanded", NULL);
  self->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW, "style-class", "login-dialog-auth-list-view",
                                    "child", self->box, "y-expand", TRUE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->scroll_view));

  g_signal_connect_object (self->box, "child-added", G_CALLBACK (update_items_layout), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (self->box, "child-removed", G_CALLBACK (update_items_layout), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect (self, "key-focus-in", G_CALLBACK (on_list_key_focus_in), NULL);
  return self;
}

static void
on_list_item_clicked (ShellAuthListItem *item,
                      int                button,
                      ShellAuthList     *self)
{
  g_signal_emit (self, list_signals[LIST_ACTIVATE], 0, item->key);
}

static void
on_list_item_focus (ShellAuthListItem *item,
                    ShellAuthList     *self)
{
  /* Keep the focused item front-and-center */
  scroll_to_actor (self->scroll_view, CLUTTER_ACTOR (item));
}

void
shell_auth_list_add_item (ShellAuthList *self,
                          const char    *key,
                          JsonObject    *content)
{
  ShellAuthListItem *item = g_hash_table_lookup (self->items, key);

  if (item)
    {
      g_hash_table_remove (self->items, key);
      clutter_actor_destroy (CLUTTER_ACTOR (item));
    }

  item = auth_list_item_new (key, content);
  clutter_actor_add_child (self->box, CLUTTER_ACTOR (item));
  g_hash_table_insert (self->items, g_strdup (key), item);

  g_signal_connect_object (item, "clicked", G_CALLBACK (on_list_item_clicked), self, 0);
  g_signal_connect_object (item, "key-focus-in", G_CALLBACK (on_list_item_focus), self, 0);

  move_focus_to_items (ST_WIDGET (self), shell_auth_list_get_n_items (self));
}

void
shell_auth_list_clear (ShellAuthList *self)
{
  clutter_actor_destroy_all_children (self->box);
  g_hash_table_remove_all (self->items);
}

guint
shell_auth_list_get_n_items (ShellAuthList *self)
{
  return g_hash_table_size (self->items);
}

/* QR code */

#define QR_CODE_DEFAULT_SIZE 150

struct _ShellQrCode
{
  StBin parent_instance;
  char *text;
  gboolean have_fg;
  CoglColor fg;
  GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE (ShellQrCode, shell_qr_code, ST_TYPE_BIN)

static void
on_qr_generated (GObject      *source,
                 GAsyncResult *res,
                 gpointer      data)
{
  g_autoptr (GError) error = NULL;
  size_t size = 0;
  g_autoptr (GBytes) pixels = gnome_qr_generate_qr_code_finish (res, &size, &error);
  ShellQrCode *self;
  g_autoptr (ClutterContent) content = NULL;
  CoglContext *ctx;

  if (!pixels)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Failed to make QR code: %s", error->message);
      return;
    }

  self = SHELL_QR_CODE (data);
  ctx = clutter_backend_get_cogl_context (clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (self))));
  content = st_image_content_new_with_preferred_size (size, size);
  if (!st_image_content_set_bytes (ST_IMAGE_CONTENT (content), ctx, pixels,
                                   COGL_PIXEL_FORMAT_RGBA_8888, size, size,
                                   size * GNOME_QR_BYTES_PER_FORMAT (GNOME_QR_PIXEL_FORMAT_RGBA_8888),
                                   &error))
    {
      g_warning ("Failed to show QR code: %s", error->message);
      return;
    }
  clutter_actor_set_content (st_bin_get_child (ST_BIN (self)), content);
}

static void
qr_code_update (ShellQrCode *self)
{
  GnomeQrColor bg = GNOME_QR_COLOR_TRANSPARENT;
  GnomeQrColor fg = GNOME_QR_COLOR_BLACK;

  if (!self->text)
    return;

  if (self->have_fg)
    fg = (GnomeQrColor) { self->fg.red, self->fg.green, self->fg.blue, self->fg.alpha };

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();

  gnome_qr_generate_qr_code_async (self->text, 0, &bg, &fg, GNOME_QR_PIXEL_FORMAT_RGBA_8888,
                                   GNOME_QR_ECC_LEVEL_LOW, self->cancellable,
                                   on_qr_generated, self);
}

static void
shell_qr_code_allocate (ClutterActor          *actor,
                        const ClutterActorBox *box)
{
  ClutterActorBox square = *box;
  float side = MIN (box->x2 - box->x1, box->y2 - box->y1);

  clutter_actor_box_set_size (&square, side, side);
  CLUTTER_ACTOR_CLASS (shell_qr_code_parent_class)->allocate (actor, &square);
}

static void
shell_qr_code_style_changed (StWidget *widget)
{
  ShellQrCode *self = SHELL_QR_CODE (widget);
  CoglColor fg;

  ST_WIDGET_CLASS (shell_qr_code_parent_class)->style_changed (widget);

  if (!clutter_actor_get_parent (CLUTTER_ACTOR (widget)))
    return;

  st_theme_node_get_foreground_color (st_widget_get_theme_node (widget), &fg);
  if (self->have_fg && cogl_color_equal (&self->fg, &fg))
    return;

  self->fg = fg;
  self->have_fg = TRUE;
  qr_code_update (self);
}

static void
shell_qr_code_dispose (GObject *object)
{
  ShellQrCode *self = SHELL_QR_CODE (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  G_OBJECT_CLASS (shell_qr_code_parent_class)->dispose (object);
}

static void
shell_qr_code_finalize (GObject *object)
{
  g_free (SHELL_QR_CODE (object)->text);
  G_OBJECT_CLASS (shell_qr_code_parent_class)->finalize (object);
}

static void
shell_qr_code_class_init (ShellQrCodeClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_qr_code_dispose;
  G_OBJECT_CLASS (klass)->finalize = shell_qr_code_finalize;
  CLUTTER_ACTOR_CLASS (klass)->allocate = shell_qr_code_allocate;
  ST_WIDGET_CLASS (klass)->style_changed = shell_qr_code_style_changed;
}

static void
shell_qr_code_init (ShellQrCode *self)
{
}

ShellQrCode *
shell_qr_code_new (int size)
{
  ShellQrCode *self;

  if (size <= 0)
    size = QR_CODE_DEFAULT_SIZE;
  self = g_object_new (SHELL_TYPE_QR_CODE, "style-class", "qr-code",
                       "width", (float) size, "height", (float) size,
                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  st_bin_set_child (ST_BIN (self),
                    g_object_new (CLUTTER_TYPE_ACTOR,
                                  "x-expand", TRUE, "y-expand", TRUE,
                                  "x-align", CLUTTER_ACTOR_ALIGN_FILL,
                                  "y-align", CLUTTER_ACTOR_ALIGN_FILL,
                                  "minification-filter", CLUTTER_SCALING_FILTER_NEAREST,
                                  "magnification-filter", CLUTTER_SCALING_FILTER_NEAREST,
                                  NULL));
  return self;
}

void
shell_qr_code_set_text (ShellQrCode *self,
                        const char  *text)
{
  if (g_strcmp0 (self->text, text) == 0)
    return;
  g_free (self->text);
  self->text = g_strdup (text);
  qr_code_update (self);
}

/* Web login */

#define QR_CODE_SIZE 150
#define WEB_LOGIN_SPINNER_SIZE 35
#define URL_LABEL_LONG_THRESHOLD 45

/* Lets a too wide label overflow its box on both sides, centered */
#define SHELL_TYPE_LABEL_OVERLAY_LAYOUT (shell_label_overlay_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellLabelOverlayLayout, shell_label_overlay_layout,
                      SHELL, LABEL_OVERLAY_LAYOUT, ClutterLayoutManager)

struct _ShellLabelOverlayLayout
{
  ClutterLayoutManager parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellLabelOverlayLayout, shell_label_overlay_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
label_overlay_get_preferred_width (ClutterLayoutManager *layout,
                                   ClutterActor         *container,
                                   float                 for_height,
                                   float                *min,
                                   float                *nat)
{
  *min = *nat = 0;
}

static void
label_overlay_get_preferred_height (ClutterLayoutManager *layout,
                                    ClutterActor         *container,
                                    float                 for_width,
                                    float                *min,
                                    float                *nat)
{
  ClutterActor *child = clutter_actor_get_first_child (container);

  if (child)
    clutter_actor_get_preferred_height (child, for_width, min, nat);
  else
    *min = *nat = 0;
}

static void
label_overlay_allocate (ClutterLayoutManager  *layout,
                        ClutterActor          *container,
                        const ClutterActorBox *box)
{
  ClutterActor *child = clutter_actor_get_first_child (container);
  ClutterActorBox overflow;
  float nat_width, center;

  if (!child)
    return;

  clutter_actor_get_preferred_width (child, -1, NULL, &nat_width);
  if (nat_width <= box->x2 - box->x1)
    {
      clutter_actor_allocate (child, box);
      return;
    }

  center = (box->x1 + box->x2) / 2;
  overflow = (ClutterActorBox) { floorf (center - nat_width / 2), box->y1,
                                 floorf (center + nat_width / 2), box->y2 };
  clutter_actor_allocate (child, &overflow);
}

static void
shell_label_overlay_layout_class_init (ShellLabelOverlayLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  layout_class->get_preferred_width = label_overlay_get_preferred_width;
  layout_class->get_preferred_height = label_overlay_get_preferred_height;
  layout_class->allocate = label_overlay_allocate;
}

static void
shell_label_overlay_layout_init (ShellLabelOverlayLayout *self)
{
}

struct _ShellWebLoginDialog
{
  StWidget parent_instance;

  ClutterActor *prompt;
  ClutterActor *title_label;
  ShellQrCode *qr_code;
  ClutterActor *url_label;
  ClutterActor *code_box;
  ClutterActor *code_label;

  ClutterActor *button_box;
  ClutterActor *cancel_button;
  ClutterActor *spinner_frame;
  ShellSpinner *spinner;
  gboolean loading;
};

G_DEFINE_FINAL_TYPE (ShellWebLoginDialog, shell_web_login_dialog, ST_TYPE_WIDGET)

enum { WEB_CANCEL, WEB_DONE, WEB_LOADING, N_WEB_SIGNALS };
static guint web_signals[N_WEB_SIGNALS];

static char *
format_url_for_display (const char *url)
{
  g_autofree char *trimmed = NULL;

  if (!url || !*url)
    return g_strdup ("http://");

  trimmed = g_str_has_suffix (url, "/") ? g_strndup (url, strlen (url) - 1) : g_strdup (url);
  if (g_str_has_prefix (trimmed, "http://"))
    return g_strdup (trimmed + strlen ("http://"));
  if (g_str_has_prefix (trimmed, "https://"))
    return g_strdup (trimmed + strlen ("https://"));
  return g_steal_pointer (&trimmed);
}

static void
web_login_set_loading (ShellWebLoginDialog *self,
                       gboolean             loading)
{
  gboolean reactive = clutter_actor_get_reactive (CLUTTER_ACTOR (self));

  clutter_actor_set_opacity (self->prompt, loading ? 128 : 255);
  for (ClutterActor *b = clutter_actor_get_first_child (self->button_box); b;
       b = clutter_actor_get_next_sibling (b))
    {
      if (b == self->cancel_button)
        continue;
      clutter_actor_set_opacity (b, loading ? 128 : 255);
      st_widget_set_can_focus (ST_WIDGET (b), loading ? FALSE : reactive);
      clutter_actor_set_reactive (b, loading ? FALSE : reactive);
    }

  if (loading)
    {
      clutter_actor_grab_key_focus (self->cancel_button);
      clutter_actor_show (self->spinner_frame);
      shell_spinner_play (self->spinner);
    }
  else
    {
      clutter_actor_hide (self->spinner_frame);
      shell_spinner_stop (self->spinner);
    }

  self->loading = loading;
  g_signal_emit (self, web_signals[WEB_LOADING], 0);
}

void
shell_web_login_dialog_stop_loading (ShellWebLoginDialog *self)
{
  web_login_set_loading (self, FALSE);
}

gboolean
shell_web_login_dialog_get_loading (ShellWebLoginDialog *self)
{
  return self->loading;
}

static void
on_web_cancel (StButton            *button,
               int                  mouse_button,
               ShellWebLoginDialog *self)
{
  g_signal_emit (self, web_signals[WEB_CANCEL], 0);
}

static void
on_web_done (StButton            *button,
             int                  mouse_button,
             ShellWebLoginDialog *self)
{
  web_login_set_loading (self, TRUE);
  g_signal_emit (self, web_signals[WEB_DONE], 0);
}

static ClutterActor *
web_login_add_button (ShellWebLoginDialog *self,
                      const char          *label,
                      GCallback            callback,
                      gboolean             is_default)
{
  ClutterActor *button = g_object_new (ST_TYPE_BUTTON,
                                       "style-class", "web-login-prompt-button",
                                       "can-focus", TRUE,
                                       "accessible-name", label,
                                       "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                       "x-expand", TRUE,
                                       "child", new_label (label, "login-button-label"),
                                       NULL);

  g_signal_connect_object (button, "clicked", callback, self, 0);
  g_object_set_data (G_OBJECT (button), "shell-default", GINT_TO_POINTER (is_default));
  clutter_actor_add_child (self->button_box, button);

  g_object_bind_property (self, "reactive", button, "reactive", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "reactive", button, "can-focus", G_BINDING_SYNC_CREATE);
  return button;
}

static void
on_web_reactive (ShellWebLoginDialog *self)
{
  clutter_actor_set_opacity (CLUTTER_ACTOR (self),
                             clutter_actor_get_reactive (CLUTTER_ACTOR (self)) ? 255 : 128);
}

static void
shell_web_login_dialog_key_focus_in (ClutterActor *actor)
{
  ShellWebLoginDialog *self = SHELL_WEB_LOGIN_DIALOG (actor);

  for (ClutterActor *b = clutter_actor_get_first_child (self->button_box); b;
       b = clutter_actor_get_next_sibling (b))
    if (g_object_get_data (G_OBJECT (b), "shell-default"))
      {
        clutter_actor_grab_key_focus (b);
        return;
      }
}

static void
shell_web_login_dialog_class_init (ShellWebLoginDialogClass *klass)
{
  GType type = G_TYPE_FROM_CLASS (klass);

  CLUTTER_ACTOR_CLASS (klass)->key_focus_in = shell_web_login_dialog_key_focus_in;

  web_signals[WEB_CANCEL] = g_signal_new ("cancel", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                          G_TYPE_NONE, 0);
  web_signals[WEB_DONE] = g_signal_new ("done", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                        G_TYPE_NONE, 0);
  web_signals[WEB_LOADING] = g_signal_new ("loading", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                           G_TYPE_NONE, 0);
}

static void
shell_web_login_dialog_init (ShellWebLoginDialog *self)
{
}

ShellWebLoginDialog *
shell_web_login_dialog_new (void)
{
  ShellWebLoginDialog *self = g_object_new (SHELL_TYPE_WEB_LOGIN_DIALOG,
                                            "layout-manager", clutter_bin_layout_new (),
                                            "x-expand", TRUE, "y-expand", TRUE,
                                            "visible", FALSE, NULL);
  ClutterActor *content, *url_bin, *code_title;

  g_signal_connect (self, "notify::reactive", G_CALLBACK (on_web_reactive), NULL);
  on_web_reactive (self);

  content = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                          "x-expand", TRUE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), content);

  self->prompt = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "web-login-prompt",
                               "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_add_child (content, self->prompt);

  self->title_label = new_label (NULL, "web-login-title-label");
  label_set_wrap (self->title_label);
  clutter_actor_add_child (self->prompt, self->title_label);

  self->qr_code = shell_qr_code_new (QR_CODE_SIZE);
  clutter_actor_add_child (self->prompt, CLUTTER_ACTOR (self->qr_code));

  self->url_label = g_object_new (ST_TYPE_LABEL, "style-class", "web-login-url-label",
                                  "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  url_bin = g_object_new (ST_TYPE_WIDGET,
                          "layout-manager", g_object_new (SHELL_TYPE_LABEL_OVERLAY_LAYOUT, NULL),
                          "x-expand", TRUE, NULL);
  clutter_actor_add_child (url_bin, self->url_label);
  clutter_actor_add_child (self->prompt, url_bin);

  self->code_box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "x-expand", TRUE, "visible", FALSE, NULL);
  code_title = new_label (_("Login code: "), "web-login-code-title-label");
  clutter_actor_add_child (self->code_box, code_title);
  self->code_label = new_label (NULL, "web-login-code-label");
  clutter_actor_add_child (self->code_box, self->code_label);
  clutter_actor_add_child (self->prompt, self->code_box);

  self->button_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                   "x-align", CLUTTER_ACTOR_ALIGN_CENTER, "x-expand", TRUE, NULL);
  clutter_box_layout_set_homogeneous (CLUTTER_BOX_LAYOUT (clutter_actor_get_layout_manager (self->button_box)),
                                      TRUE);
  clutter_actor_add_child (content, self->button_box);

  self->spinner_frame = g_object_new (ST_TYPE_WIDGET, "layout-manager", clutter_bin_layout_new (),
                                      "style-class", "web-login-spinner", NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->spinner_frame);
  self->spinner = shell_spinner_new (WEB_LOGIN_SPINNER_SIZE, FALSE, TRUE);
  clutter_actor_add_child (self->spinner_frame, CLUTTER_ACTOR (self->spinner));

  shell_web_login_dialog_update (self, NULL, NULL, NULL, FALSE);
  return self;
}

void
shell_web_login_dialog_update (ShellWebLoginDialog *self,
                               const char          *message,
                               const char          *url,
                               const char          *code,
                               gboolean             with_done)
{
  web_login_set_loading (self, FALSE);

  if (message)
    st_label_set_text (ST_LABEL (self->title_label), message);

  if (url)
    {
      g_autofree char *shown = format_url_for_display (url);

      shell_qr_code_set_text (self->qr_code, url);
      st_label_set_text (ST_LABEL (self->url_label), shown);
      if (g_utf8_strlen (shown, -1) > URL_LABEL_LONG_THRESHOLD)
        st_widget_add_style_class_name (ST_WIDGET (self->url_label), "web-login-url-label-long");
      else
        st_widget_remove_style_class_name (ST_WIDGET (self->url_label), "web-login-url-label-long");
    }

  if (code)
    {
      st_label_set_text (ST_LABEL (self->code_label), code);
      clutter_actor_show (self->code_box);
    }
  else
    {
      clutter_actor_hide (self->code_box);
    }

  clutter_actor_destroy_all_children (self->button_box);
  self->cancel_button = web_login_add_button (self, _("Cancel"), G_CALLBACK (on_web_cancel), FALSE);
  if (with_done)
    web_login_add_button (self, _("Done"), G_CALLBACK (on_web_done), TRUE);
}

/* Login options menu button */

#define VISIBILITY_ANIMATION_TIME 200

typedef struct
{
  char *key;           /* the item as JSON, compared as text */
  JsonObject *item;
  ClutterActor *menu_item;
  ClutterActor *icon;  /* indicator only */
  gboolean active;
} MenuEntry;

typedef struct
{
  char *name;          /* NULL for the unnamed section */
  ShellPopupMenuBase *section;
} MenuSection;

struct _ShellAuthMenuButton
{
  StButton parent_instance;

  gboolean read_only;
  gboolean indicator;
  gboolean animate_visibility;
  GStrv section_order;
  int target_visibility;   /* -1 until set */

  ShellPopupMenu *menu;
  ShellPopupMenuManager *manager;
  GPtrArray *entries;      /* MenuEntry * */
  GPtrArray *sections;     /* MenuSection * */

  ClutterActor *icons_box;
  ClutterActor *description_label;
};

G_DEFINE_FINAL_TYPE (ShellAuthMenuButton, shell_auth_menu_button, ST_TYPE_BUTTON)

enum { ACTIVE_ITEM_CHANGED, N_MENU_SIGNALS };
static guint menu_signals[N_MENU_SIGNALS];

static void
menu_entry_free (MenuEntry *e)
{
  g_free (e->key);
  json_object_unref (e->item);
  g_free (e);
}

static void
menu_section_free (MenuSection *s)
{
  g_free (s->name);
  g_object_unref (s->section);
  g_free (s);
}

static char *
item_key (JsonObject *item)
{
  g_autoptr (JsonNode) node = json_node_init_object (json_node_alloc (), item);

  return json_to_string (node, FALSE);
}

static gboolean
item_matches (JsonObject *item,
              JsonObject *criteria)
{
  g_autoptr (GList) members = criteria ? json_object_get_members (criteria) : NULL;

  for (GList *l = members; l; l = l->next)
    {
      JsonNode *want = json_object_get_member (criteria, l->data);
      JsonNode *have = json_object_get_member (item, l->data);

      if (!have || !json_node_equal (have, want))
        return FALSE;
    }
  return TRUE;
}

static JsonObject *
section_criteria (const char *section)
{
  JsonObject *criteria = json_object_new ();

  if (section)
    json_object_set_string_member (criteria, "sectionName", section);
  else
    json_object_set_null_member (criteria, "sectionName");
  return criteria;
}

static GPtrArray *
find_entries (ShellAuthMenuButton *self,
              JsonObject          *criteria)
{
  GPtrArray *found = g_ptr_array_new ();

  for (guint i = 0; i < self->entries->len; i++)
    {
      MenuEntry *e = self->entries->pdata[i];

      if (item_matches (e->item, criteria))
        g_ptr_array_add (found, e);
    }
  return found;
}

static guint
section_item_count (ShellAuthMenuButton *self,
                    const char          *section)
{
  g_autoptr (JsonObject) criteria = section_criteria (section);
  g_autoptr (GPtrArray) found = find_entries (self, criteria);

  return found->len;
}

static void
update_ornament (ShellAuthMenuButton *self)
{
  for (guint i = 0; i < self->entries->len; i++)
    {
      MenuEntry *e = self->entries->pdata[i];

      shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (e->menu_item),
                                               e->active ? SHELL_POPUP_ORNAMENT_DOT
                                                         : SHELL_POPUP_ORNAMENT_NO_DOT);
    }
}

static gboolean
can_be_visible (ShellAuthMenuButton *self)
{
  gboolean any = FALSE;

  if (self->indicator)
    return self->entries->len > 0;

  /* A section shows only when it offers a choice */
  for (guint i = 0; i < self->sections->len; i++)
    {
      MenuSection *s = self->sections->pdata[i];
      gboolean visible = section_item_count (self, s->name) > 1;

      shell_actor_set_visible (shell_popup_menu_base_get_actor (s->section), visible);
      any |= visible;
    }
  return any;
}

static void
on_hidden (ClutterActor *actor,
           gboolean      finished,
           gpointer      data)
{
  if (finished)
    clutter_actor_hide (actor);
}

void
shell_auth_menu_button_update_visibility (ShellAuthMenuButton *self,
                                          gboolean             visible)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  visible = visible && can_be_visible (self);

  if (self->target_visibility == visible)
    return;
  self->target_visibility = visible;

  if (self->animate_visibility)
    {
      if (visible)
        {
          clutter_actor_set_opacity (actor, 0);
          clutter_actor_show (actor);
          shell_ease_opacity (actor, 255, VISIBILITY_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                              NULL, NULL);
        }
      else
        {
          shell_ease_opacity (actor, 0, VISIBILITY_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                              on_hidden, NULL);
        }
    }
  else
    {
      clutter_actor_set_opacity (actor, visible ? 255 : 0);
      shell_actor_set_visible (actor, visible);
    }
}

static ClutterActor *
auth_menu_item_new (JsonObject *item,
                    gboolean    interactive)
{
  const char *name = shell_auth_mechanism_get_string (item, "name");
  const char *description = shell_auth_mechanism_get_string (item, "description");
  const char *icon_name = shell_auth_mechanism_get_string (item, "iconName");
  ClutterActor *menu_item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM,
                                          "interactive", interactive, NULL);
  ClutterActor *name_label;

  if (description && icon_name)
    {
      ClutterActor *box;

      clutter_actor_add_child (menu_item,
                               g_object_new (ST_TYPE_ICON,
                                             "style-class", "login-dialog-auth-menu-item-icon",
                                             "icon-name", icon_name,
                                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL));
      box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                          "style-class", "login-dialog-auth-menu-item-box", NULL);
      name_label = new_label (name, "login-dialog-auth-menu-item-box-name");
      clutter_actor_add_child (box, name_label);
      clutter_actor_add_child (box, new_label (description, "login-dialog-auth-menu-item-box-description"));
      clutter_actor_add_child (menu_item, box);
    }
  else
    {
      /* Without extra info, the default style */
      name_label = g_object_new (ST_TYPE_LABEL, "text", name, "y-expand", TRUE,
                                 "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
      clutter_actor_add_child (menu_item, name_label);
    }
  st_widget_set_label_actor (ST_WIDGET (menu_item), name_label);
  return menu_item;
}

static MenuSection *
get_section (ShellAuthMenuButton *self,
             const char          *name)
{
  ShellPopupMenuBase *menu = SHELL_POPUP_MENU_BASE (self->menu);
  MenuSection *s, *unnamed = NULL;
  int order = -1;

  for (guint i = 0; i < self->sections->len; i++)
    {
      s = self->sections->pdata[i];
      if (g_strcmp0 (s->name, name) == 0)
        return s;
      if (!s->name)
        unnamed = s;
    }

  s = g_new0 (MenuSection, 1);
  s->name = g_strdup (name);
  s->section = SHELL_POPUP_MENU_BASE (g_object_ref_sink (shell_popup_menu_section_new ()));
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_actor (s->section)),
                                  "login-dialog-auth-menu-item-section");

  if (name)
    {
      ShellPopupMenuItem *title = g_object_new (SHELL_TYPE_POPUP_MENU_ITEM, "text", name,
                                                "interactive", FALSE, "can-focus", FALSE, NULL);
      StLabel *label = shell_popup_menu_item_get_label (title);

      st_widget_set_style_class_name (ST_WIDGET (label), "login-dialog-auth-menu-item-section-label");
      clutter_actor_set_x_expand (CLUTTER_ACTOR (label), TRUE);
      clutter_actor_set_x_align (CLUTTER_ACTOR (label), CLUTTER_ACTOR_ALIGN_CENTER);
      shell_popup_menu_base_add_menu_item (s->section, G_OBJECT (title), -1);
    }

  if (!name)
    {
      /* The unnamed section is always last */
      shell_popup_menu_base_add_menu_item (menu, G_OBJECT (s->section), -1);
    }
  else
    {
      for (int i = 0; self->section_order && self->section_order[i]; i++)
        if (g_str_equal (self->section_order[i], name))
          {
            order = i;
            break;
          }

      if (order != -1)
        {
          shell_popup_menu_base_add_menu_item (menu, G_OBJECT (s->section), order);
        }
      else if (unnamed)
        {
          g_autoptr (GList) items = shell_popup_menu_base_get_menu_items (menu);

          shell_popup_menu_base_add_menu_item (menu, G_OBJECT (s->section),
                                               g_list_index (items, unnamed->section));
        }
      else
        {
          shell_popup_menu_base_add_menu_item (menu, G_OBJECT (s->section), -1);
        }
    }

  g_ptr_array_add (self->sections, s);
  return s;
}

static void
on_menu_item_activate (ShellPopupBaseMenuItem *menu_item,
                       ClutterEvent           *event,
                       ShellAuthMenuButton    *self)
{
  for (guint i = 0; i < self->entries->len; i++)
    {
      MenuEntry *e = self->entries->pdata[i];

      if (e->menu_item == CLUTTER_ACTOR (menu_item))
        {
          g_autoptr (JsonObject) item = json_object_ref (e->item);

          shell_auth_menu_button_set_active_item (self, item);
          return;
        }
    }
}

void
shell_auth_menu_button_add_item (ShellAuthMenuButton *self,
                                 JsonObject          *item)
{
  g_autofree char *key = item_key (item);
  const char *section = shell_auth_mechanism_get_string (item, "sectionName");
  const char *icon_name = shell_auth_mechanism_get_string (item, "iconName");
  MenuEntry *e;

  for (guint i = 0; i < self->entries->len; i++)
    if (g_str_equal (((MenuEntry *) self->entries->pdata[i])->key, key))
      {
        g_warning ("Duplicate login option %s", key);
        return;
      }
  if (!shell_auth_mechanism_get_string (item, "name"))
    {
      g_warning ("Login option %s lacks a name", key);
      return;
    }

  e = g_new0 (MenuEntry, 1);
  e->key = g_steal_pointer (&key);
  e->item = json_object_ref (item);

  if (self->indicator && icon_name)
    {
      e->icon = g_object_new (ST_TYPE_ICON, "icon-name", icon_name,
                              "style-class", "login-dialog-auth-menu-button-indicator-icon", NULL);
      clutter_actor_add_child (self->icons_box, e->icon);
    }

  e->menu_item = auth_menu_item_new (item, !self->read_only);
  g_signal_connect_object (e->menu_item, "activate", G_CALLBACK (on_menu_item_activate), self, 0);
  shell_popup_menu_base_add_menu_item (get_section (self, section)->section,
                                       G_OBJECT (e->menu_item), -1);
  g_ptr_array_add (self->entries, e);

  shell_auth_menu_button_update_visibility (self, TRUE);
}

/**
 * shell_auth_menu_button_clear_items:
 * @self: the button
 * @criteria: (nullable): which items; all when %NULL
 */
void
shell_auth_menu_button_clear_items (ShellAuthMenuButton *self,
                                    JsonObject          *criteria)
{
  g_autoptr (GPtrArray) found = find_entries (self, criteria);

  for (guint i = 0; i < found->len; i++)
    {
      MenuEntry *e = found->pdata[i];

      if (e->icon)
        clutter_actor_destroy (e->icon);
      clutter_actor_destroy (e->menu_item);
      g_ptr_array_remove (self->entries, e);
    }

  for (guint i = 0; i < self->sections->len; i++)
    {
      MenuSection *s = self->sections->pdata[i];

      if (section_item_count (self, s->name) == 0)
        {
          shell_popup_menu_base_destroy (s->section);
          g_ptr_array_remove_index (self->sections, i--);
        }
    }

  update_ornament (self);
  shell_auth_menu_button_update_visibility (self, TRUE);
  if (self->indicator)
    shell_auth_menu_button_update_description_label (self);
}

static MenuEntry *
resolve_entry (ShellAuthMenuButton *self,
               JsonObject          *criteria)
{
  g_autoptr (GPtrArray) found = find_entries (self, criteria);

  if (found->len != 1)
    {
      if (found->len > 1)
        g_warning ("Matched multiple login options");
      return NULL;
    }
  return found->pdata[0];
}

/**
 * shell_auth_menu_button_set_active_item:
 * @self: the button
 * @criteria: which item
 */
void
shell_auth_menu_button_set_active_item (ShellAuthMenuButton *self,
                                        JsonObject          *criteria)
{
  MenuEntry *e = criteria ? resolve_entry (self, criteria) : NULL;
  const char *section;
  g_autoptr (JsonObject) in_section = NULL;
  g_autoptr (GPtrArray) siblings = NULL;

  if (!e || e->active)
    return;

  section = shell_auth_mechanism_get_string (e->item, "sectionName");
  in_section = section_criteria (section);
  siblings = find_entries (self, in_section);
  for (guint i = 0; i < siblings->len; i++)
    ((MenuEntry *) siblings->pdata[i])->active = FALSE;

  e->active = TRUE;
  update_ornament (self);
  g_signal_emit (self, menu_signals[ACTIVE_ITEM_CHANGED], 0, section);
}

/**
 * shell_auth_menu_button_get_active_item:
 * @self: the button
 * @criteria: (nullable): where to look
 *
 * Returns: (transfer full) (nullable): a copy of the active item
 */
JsonObject *
shell_auth_menu_button_get_active_item (ShellAuthMenuButton *self,
                                        JsonObject          *criteria)
{
  g_autoptr (GPtrArray) found = find_entries (self, criteria);
  MenuEntry *active = NULL;
  g_autoptr (JsonParser) parser = json_parser_new ();

  for (guint i = 0; i < found->len; i++)
    {
      MenuEntry *e = found->pdata[i];

      if (!e->active)
        continue;
      if (active)
        {
          g_warning ("Multiple active login options");
          return NULL;
        }
      active = e;
    }

  if (!active || !json_parser_load_from_data (parser, active->key, -1, NULL))
    return NULL;
  return json_object_ref (json_node_get_object (json_parser_get_root (parser)));
}

void
shell_auth_menu_button_update_description_label (ShellAuthMenuButton *self)
{
  const char *description = NULL;

  if (!self->description_label)
    return;
  if (self->entries->len == 1)
    description = shell_auth_mechanism_get_string (((MenuEntry *) self->entries->pdata[0])->item,
                                                   "description");
  st_label_set_text (ST_LABEL (self->description_label), description ? description : "");
  shell_actor_set_visible (self->description_label, description && *description);
}

void
shell_auth_menu_button_close_menu (ShellAuthMenuButton *self)
{
  shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);
}

static void
shell_auth_menu_button_clicked (StButton *button,
                                int       mouse_button)
{
  ShellAuthMenuButton *self = SHELL_AUTH_MENU_BUTTON (button);
  guint visible = 0;

  /* With one item, the indicator already shows everything about it */
  if (self->indicator)
    {
      for (guint i = 0; i < self->entries->len; i++)
        visible += clutter_actor_is_visible (((MenuEntry *) self->entries->pdata[i])->menu_item);
      if (visible <= 1)
        return;
    }

  shell_popup_menu_base_toggle (SHELL_POPUP_MENU_BASE (self->menu));
}

static void
shell_auth_menu_button_dispose (GObject *object)
{
  ShellAuthMenuButton *self = SHELL_AUTH_MENU_BUTTON (object);

  if (self->menu)
    shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (self->menu));
  g_clear_object (&self->menu);
  g_clear_object (&self->manager);
  g_clear_pointer (&self->entries, g_ptr_array_unref);
  g_clear_pointer (&self->sections, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_auth_menu_button_parent_class)->dispose (object);
}

static void
shell_auth_menu_button_finalize (GObject *object)
{
  g_strfreev (SHELL_AUTH_MENU_BUTTON (object)->section_order);
  G_OBJECT_CLASS (shell_auth_menu_button_parent_class)->finalize (object);
}

static void
shell_auth_menu_button_class_init (ShellAuthMenuButtonClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_auth_menu_button_dispose;
  G_OBJECT_CLASS (klass)->finalize = shell_auth_menu_button_finalize;
  ST_BUTTON_CLASS (klass)->clicked = shell_auth_menu_button_clicked;

  menu_signals[ACTIVE_ITEM_CHANGED] =
    g_signal_new ("active-item-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
shell_auth_menu_button_init (ShellAuthMenuButton *self)
{
  self->target_visibility = -1;
  self->entries = g_ptr_array_new_with_free_func ((GDestroyNotify) menu_entry_free);
  self->sections = g_ptr_array_new_with_free_func ((GDestroyNotify) menu_section_free);
}

static ShellAuthMenuButton *
auth_menu_button_new (const char * const *section_order,
                      gboolean            read_only,
                      gboolean            animate_visibility)
{
  ShellAuthMenuButton *self =
    g_object_new (SHELL_TYPE_AUTH_MENU_BUTTON,
                  "icon-name", "cog-wheel-symbolic",
                  "style-class", "login-dialog-button login-dialog-auth-menu-button",
                  "can-focus", TRUE,
                  "accessible-role", ATK_ROLE_MENU,
                  "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                  "visible", FALSE,
                  NULL);
  ShellPopupMenuBase *menu;

  self->read_only = read_only;
  self->animate_visibility = animate_visibility;
  self->section_order = g_strdupv ((char **) section_order);
  g_object_bind_property (self, "reactive", self, "can-focus", G_BINDING_SYNC_CREATE);

  self->menu = g_object_ref_sink (shell_popup_menu_new (CLUTTER_ACTOR (self), 0, ST_SIDE_BOTTOM));
  menu = SHELL_POPUP_MENU_BASE (self->menu);
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_box (menu)),
                                  "login-dialog-auth-menu-button-popup");
  clutter_actor_add_child (ui_group (), shell_popup_menu_base_get_actor (menu));
  clutter_actor_hide (shell_popup_menu_base_get_actor (menu));

  self->manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_NONE);
  shell_popup_menu_manager_add_menu (self->manager, menu, -1);
  return self;
}

/**
 * shell_auth_menu_button_new:
 * @section_order: (nullable) (array zero-terminated=1): section names, in order
 * @animate_visibility: whether showing and hiding fades
 *
 * Returns: (transfer floating): a login options button
 */
ShellAuthMenuButton *
shell_auth_menu_button_new (const char * const *section_order,
                            gboolean            animate_visibility)
{
  return auth_menu_button_new (section_order, FALSE, animate_visibility);
}

/**
 * shell_auth_menu_button_new_indicator:
 * @animate_visibility: whether showing and hiding fades
 *
 * A read-only variant showing the background methods' icons and, with one
 * method, its description.
 *
 * Returns: (transfer floating): an indicator
 */
ShellAuthMenuButton *
shell_auth_menu_button_new_indicator (gboolean animate_visibility)
{
  ShellAuthMenuButton *self = auth_menu_button_new (NULL, TRUE, animate_visibility);
  ClutterActor *container;

  self->indicator = TRUE;

  container = g_object_new (ST_TYPE_BOX_LAYOUT, "x-align", CLUTTER_ACTOR_ALIGN_START, NULL);
  self->icons_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                  "style-class", "login-dialog-auth-menu-button-indicator-icons",
                                  "x-expand", TRUE, "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (container, self->icons_box);
  self->description_label = g_object_new (ST_TYPE_LABEL,
                                          "style-class", "login-dialog-auth-menu-button-indicator-description",
                                          "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                          "visible", FALSE, NULL);
  clutter_actor_add_child (container, self->description_label);
  st_bin_set_child (ST_BIN (self), container);

  st_widget_add_style_class_name (ST_WIDGET (self), "login-dialog-auth-menu-button-indicator");
  return self;
}

/* "Session Already Running" */

#define CONFLICT_SPINNER_SIZE 32
#define DIM_BRIGHTNESS 0.7
#define DIM_BRIGHTNESS_NAME "conflicting-session-dialog-dim"
#define SPINNER_DELAY 3000
#define SPINNER_ANIMATION_TIME 200

struct _ShellConflictingSessionDialog
{
  ShellModalDialog parent_instance;
  StButton *cancel_button;
  StButton *force_stop_button;
  ShellSpinner *spinner;
  ClutterEffect *dim_effect;
};

G_DEFINE_FINAL_TYPE (ShellConflictingSessionDialog, shell_conflicting_session_dialog,
                     SHELL_TYPE_MODAL_DIALOG)

enum { CONFLICT_CANCEL, CONFLICT_FORCE_STOP, N_CONFLICT_SIGNALS };
static guint conflict_signals[N_CONFLICT_SIGNALS];

static void
shell_conflicting_session_dialog_class_init (ShellConflictingSessionDialogClass *klass)
{
  GType type = G_TYPE_FROM_CLASS (klass);

  conflict_signals[CONFLICT_CANCEL] =
    g_signal_new ("cancel", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  conflict_signals[CONFLICT_FORCE_STOP] =
    g_signal_new ("force-stop", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_conflicting_session_dialog_init (ShellConflictingSessionDialog *self)
{
}

static gboolean
session_bool (GDBusProxy *session,
              const char *name)
{
  g_autoptr (GVariant) v = session ? g_dbus_proxy_get_cached_property (session, name) : NULL;

  return v && g_variant_get_boolean (v);
}

static void
on_conflict_cancel (gpointer data)
{
  g_signal_emit (data, conflict_signals[CONFLICT_CANCEL], 0);
}

static void
on_conflict_force_stop (gpointer data)
{
  ShellConflictingSessionDialog *self = data;
  CoglColor dim;
  g_auto (GValue) value = G_VALUE_INIT;
  guint8 v = 127 * DIM_BRIGHTNESS;

  shell_modal_dialog_pop_modal (SHELL_MODAL_DIALOG (self));

  clutter_actor_set_reactive (CLUTTER_ACTOR (self->cancel_button), FALSE);
  st_widget_set_can_focus (ST_WIDGET (self->cancel_button), FALSE);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->force_stop_button), FALSE);
  st_widget_set_can_focus (ST_WIDGET (self->force_stop_button), FALSE);

  shell_spinner_play (self->spinner);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self->spinner), 0);
  g_value_init (&value, G_TYPE_UINT);
  g_value_set_uint (&value, 255);
  shell_ease_property_full (CLUTTER_ACTOR (self->spinner), "opacity", &value,
                            SPINNER_ANIMATION_TIME, SPINNER_DELAY, FALSE,
                            CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  g_value_unset (&value);
  cogl_color_init_from_4f (&dim, v / 255.f, v / 255.f, v / 255.f, 1.f);
  g_value_init (&value, COGL_TYPE_COLOR);
  g_value_set_boxed (&value, &dim);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->dim_effect), TRUE);
  shell_ease_property_full (clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self->dim_effect)),
                            "@effects." DIM_BRIGHTNESS_NAME ".brightness", &value,
                            SPINNER_ANIMATION_TIME, SPINNER_DELAY, FALSE,
                            CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  g_signal_emit (self, conflict_signals[CONFLICT_FORCE_STOP], 0);
}

/**
 * shell_conflicting_session_dialog_new:
 * @conflicting_session: the logind session in the way
 * @greeter_session: (nullable): the login screen's own session
 *
 * Returns: (transfer floating): the dialog
 */
ShellConflictingSessionDialog *
shell_conflicting_session_dialog_new (GDBusProxy *conflicting_session,
                                      GDBusProxy *greeter_session)
{
  ShellConflictingSessionDialog *self = g_object_new (SHELL_TYPE_CONFLICTING_SESSION_DIALOG, NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  g_autoptr (GVariant) name = g_dbus_proxy_get_cached_property (conflicting_session, "Name");
  const char *user = name ? g_variant_get_string (name, NULL) : "";
  gboolean greeter_remote = session_bool (greeter_session, "Remote");
  gboolean conflict_remote = session_bool (conflicting_session, "Remote");
  g_autofree char *banner_text = NULL;
  ClutterActor *text_layout, *banner, *warning;
  ClutterActor *dialog_layout = CLUTTER_ACTOR (shell_modal_dialog_get_dialog_layout (dialog));
  ClutterConstraint *align;

  if (greeter_remote && conflict_remote)
    /* Translators: is running for <username> */
    banner_text = g_strdup_printf (_("Remote login is not possible because a remote session is already running for %s. To login remotely, you must log out from the remote session or force stop it."), user);
  else if (!greeter_remote && conflict_remote)
    /* Translators: is running for <username> */
    banner_text = g_strdup_printf (_("Login is not possible because a remote session is already running for %s. To login, you must log out from the remote session or force stop it."), user);
  else if (greeter_remote && !conflict_remote)
    /* Translators: is running for <username> */
    banner_text = g_strdup_printf (_("Remote login is not possible because a local session is already running for %s. To login remotely, you must log out from the local session or force stop it."), user);
  else
    /* Translators: is running for <username> */
    banner_text = g_strdup_printf (_("Login is not possible because a session is already running for %s. To login, you must log out from the session or force stop it."), user);

  text_layout = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "conflicting-session-dialog-content",
                              "orientation", CLUTTER_ORIENTATION_VERTICAL, "x-expand", TRUE, NULL);
  clutter_actor_add_child (text_layout, new_label (_("Session Already Running"),
                                                   "conflicting-session-dialog-title"));
  banner = new_label (banner_text, "conflicting-session-dialog-desc");
  label_set_wrap (banner);
  clutter_actor_add_child (text_layout, banner);
  warning = new_label (_("Force stopping will quit any running apps and processes, and could result in data loss"),
                       "conflicting-session-dialog-desc-warning");
  label_set_wrap (warning);
  clutter_actor_add_child (text_layout, warning);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), text_layout);

  self->dim_effect = g_object_new (CLUTTER_TYPE_BRIGHTNESS_CONTRAST_EFFECT,
                                   "name", DIM_BRIGHTNESS_NAME, "enabled", FALSE, NULL);
  clutter_actor_add_effect (dialog_layout, self->dim_effect);

  self->spinner = shell_spinner_new (CONFLICT_SPINNER_SIZE, FALSE, TRUE);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->spinner),
                                clutter_bind_constraint_new (dialog_layout, CLUTTER_BIND_POSITION, 0));
  align = clutter_align_constraint_new (dialog_layout, CLUTTER_ALIGN_BOTH, 0.5f);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->spinner), align);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_background_stack (dialog)),
                           CLUTTER_ACTOR (self->spinner));

  self->cancel_button = shell_modal_dialog_add_button (dialog, _("Cancel"), on_conflict_cancel,
                                                       self, NULL, CLUTTER_KEY_Escape, TRUE);
  self->force_stop_button = shell_modal_dialog_add_button (dialog, _("Force Stop"),
                                                           on_conflict_force_stop, self, NULL,
                                                           0, FALSE);
  return self;
}
