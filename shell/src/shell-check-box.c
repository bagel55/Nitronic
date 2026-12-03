/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellCheckBox: a toggle button with a check mark and a wrapping label.
 * Its "checked" property is StButton's. Replaces js/ui/checkBox.js.
 */

#include "config.h"

#include <clutter/clutter-pango.h>

#include "shell-check-box.h"

struct _ShellCheckBox
{
  StButton parent_instance;
  StLabel *label;
};

G_DEFINE_FINAL_TYPE (ShellCheckBox, shell_check_box, ST_TYPE_BUTTON)

static void
shell_check_box_class_init (ShellCheckBoxClass *klass)
{
}

static void
shell_check_box_init (ShellCheckBox *self)
{
  ClutterActor *container, *box;
  ClutterText *text;

  container = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, "y-expand", TRUE, NULL);
  g_object_set (self,
                "style-class", "check-box",
                "child", container,
                "button-mask", ST_BUTTON_PRIMARY,
                "toggle-mode", TRUE,
                "can-focus", TRUE,
                NULL);
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_CHECK_BOX);

  box = g_object_new (ST_TYPE_BIN, "y-align", CLUTTER_ACTOR_ALIGN_START,
                      "child", g_object_new (ST_TYPE_ICON, "icon-name", "check-symbolic", NULL),
                      NULL);
  clutter_actor_add_child (container, box);

  self->label = g_object_new (ST_TYPE_LABEL, "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  text = CLUTTER_TEXT (st_label_get_clutter_text (self->label));
  clutter_text_set_line_wrap (text, TRUE);
  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (self->label));
  clutter_actor_add_child (container, CLUTTER_ACTOR (self->label));
}

/**
 * shell_check_box_new:
 * @label: (nullable): label text
 *
 * Returns: a new #ShellCheckBox
 */
ShellCheckBox *
shell_check_box_new (const char *label)
{
  ShellCheckBox *self = g_object_new (SHELL_TYPE_CHECK_BOX, NULL);

  if (label)
    shell_check_box_set_label_text (self, label);
  return self;
}

/**
 * shell_check_box_set_label_text:
 * @self: a #ShellCheckBox
 * @label: label text
 */
void
shell_check_box_set_label_text (ShellCheckBox *self, const char *label)
{
  st_label_set_text (self->label, label);
}
