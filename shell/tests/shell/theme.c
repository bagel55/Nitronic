/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Tests St's CSS: selectors, inheritance, lengths, borders, backgrounds, fonts
 * pseudo-classes and which changes restyle which widgets, read from theme.css (installed beside the module) on the
 * shell's own theme context, whose theme, font and resolution are put back after.
 *
 * Copyright 2009, 2010 Red Hat, Inc.
 */

#include <math.h>
#include <string.h>

#include <clutter/clutter.h>
#include <clutter/clutter-pango.h>

#include "shell-global.h"
#include "st.h"
#include "test-util.h"

static ClutterActor *stage;
static StThemeNode *root;
static StThemeNode *group1;
static StThemeNode *text1;
static StThemeNode *text2;
static StThemeNode *group2;
static StThemeNode *text3;
static StThemeNode *text4;
static StThemeNode *group3;
static StThemeNode *group4;
static StThemeNode *group5;
static StThemeNode *group6;
static StThemeNode *button;
static gboolean fail;

static const char *test;
static GFile *css_file;

static void
assert_font (StThemeNode *node,
	     const char  *node_description,
	     const char  *expected)
{
  char *value = pango_font_description_to_string (st_theme_node_get_font (node));

  if (strcmp (expected, value) != 0)
    {
      g_print ("%s: %s.font: expected: %s, got: %s\n",
	       test, node_description, expected, value);
      fail = TRUE;
    }

  g_free (value);
}

static void
assert_font_features (StThemeNode *node,
                      const char  *node_description,
                      const char  *expected)
{
  char *value = st_theme_node_get_font_features (node);

  if (g_strcmp0 (expected, value) != 0)
    {
      g_print ("%s: %s.font-feature-settings: expected: %s, got: %s\n",
               test, node_description, expected, value);
      fail = TRUE;
    }

  g_free (value);
}

static char *
text_decoration_to_string (StTextDecoration decoration)
{
  GString *result = g_string_new (NULL);

  if (decoration & ST_TEXT_DECORATION_UNDERLINE)
    g_string_append(result, " underline");
  if (decoration & ST_TEXT_DECORATION_OVERLINE)
    g_string_append(result, " overline");
  if (decoration & ST_TEXT_DECORATION_LINE_THROUGH)
    g_string_append(result, " line_through");
  if (decoration & ST_TEXT_DECORATION_BLINK)
    g_string_append(result, " blink");

  if (result->len > 0)
    g_string_erase (result, 0, 1);
  else
    g_string_append(result, "none");

  return g_string_free_and_steal (result);
}

static void
assert_text_decoration (StThemeNode     *node,
			const char      *node_description,
			StTextDecoration expected)
{
  StTextDecoration value = st_theme_node_get_text_decoration (node);
  if (expected != value)
    {
      char *es = text_decoration_to_string (expected);
      char *vs = text_decoration_to_string (value);

      g_print ("%s: %s.text-decoration: expected: %s, got: %s\n",
	       test, node_description, es, vs);
      fail = TRUE;

      g_free (es);
      g_free (vs);
    }
}

static void
assert_foreground_color (StThemeNode *node,
                         const char  *node_description,
                         const char  *expected)
{
  CoglColor color;
  g_autofree char* value;

  st_theme_node_get_foreground_color (node, &color);
  value = cogl_color_to_string (&color);

  if (g_strcmp0 (expected, value) != 0)
    {
      g_print ("%s: %s.color: expected: %s, got: %s\n",
	       test, node_description, expected, value);
      fail = TRUE;
    }
}

static void
assert_background_color (StThemeNode *node,
                         const char  *node_description,
                         const char  *expected)
{
  CoglColor color;
  g_autofree char* value;

  st_theme_node_get_background_color (node, &color);
  value = cogl_color_to_string (&color);

  if (g_strcmp0 (expected, value) != 0)
    {
      g_print ("%s: %s.background-color: expected: %s, got: %s\n",
	       test, node_description, expected, value);
      fail = TRUE;
    }
}

static const char *
side_to_string (StSide side)
{
  switch (side)
    {
    case ST_SIDE_TOP:
      return "top";
    case ST_SIDE_RIGHT:
      return "right";
    case ST_SIDE_BOTTOM:
      return "bottom";
    case ST_SIDE_LEFT:
      return "left";
    default:
      return "<unknown>";
    }
}

static void
assert_border_color (StThemeNode *node,
                     const char  *node_description,
                     StSide       side,
                     const char  *expected)
{
  CoglColor color;
  g_autofree char* value;

  st_theme_node_get_border_color (node, side, &color);
  value = cogl_color_to_string (&color);

  if (g_strcmp0 (expected, value) != 0)
    {
      g_print ("%s: %s.border-%s-color: expected: %s, got: %s\n",
	       test, node_description, side_to_string (side), expected, value);
      fail = TRUE;
    }
}

static void
assert_background_image (StThemeNode *node,
			 const char  *node_description,
			 const char  *expected)
{
  GFile *value = st_theme_node_get_background_image (node);

  if (expected != NULL && value != NULL)
    {
      g_autoptr (GFile) css_dir = g_file_get_parent (css_file);
      g_autoptr (GFile) expected_file = g_file_get_child (css_dir, expected);

      if (!g_file_equal (expected_file, value))
        {
          g_autofree char *uri = g_file_get_uri (value);

          g_print ("%s: %s.background-image: expected: %s, got: %s\n",
                   test, node_description, expected, uri);
          fail = TRUE;
        }
    }
}

#define LENGTH_EPSILON 0.001

static void
assert_length (const char     *node_description,
	       const char     *property_description,
	       double          expected,
	       double          value)
{
  if (fabs (expected - value) > LENGTH_EPSILON)
    {
      g_print ("%s %s.%s: expected: %3f, got: %3f\n",
	       test, node_description, property_description, expected, value);
      fail = TRUE;
    }
}

static void
test_defaults (void)
{
  test = "defaults";
  /* font comes from context */
  assert_font (root, "stage", "sans-serif 12");
  /* black is the default foreground color */
  assert_foreground_color (root, "stage", "#000000ff");
}

static void
test_lengths (void)
{
  test = "lengths";
  /* 12pt == 16px at 96dpi */
  assert_length ("group1", "padding-top", 16.,
		 st_theme_node_get_padding (group1, ST_SIDE_TOP));
  /* 12px == 12px */
  assert_length ("group1", "padding-right", 12.,
		 st_theme_node_get_padding (group1, ST_SIDE_RIGHT));
  /* 2em == 32px (with a 12pt font) */
  assert_length ("group1", "padding-bottom", 32.,
		 st_theme_node_get_padding (group1, ST_SIDE_BOTTOM));
  /* 1in == 72pt == 96px, at 96dpi */
  assert_length ("group1", "padding-left", 96.,
		 st_theme_node_get_padding (group1, ST_SIDE_LEFT));

  /* 12pt == 16px at 96dpi */
  assert_length ("group1", "margin-top", 16.,
		 st_theme_node_get_margin (group1, ST_SIDE_TOP));
  /* 12px == 12px */
  assert_length ("group1", "margin-right", 12.,
		 st_theme_node_get_margin (group1, ST_SIDE_RIGHT));
  /* 2em == 32px (with a 12pt font) */
  assert_length ("group1", "margin-bottom", 32.,
		 st_theme_node_get_margin (group1, ST_SIDE_BOTTOM));
  /* 1in == 72pt == 96px, at 96dpi */
  assert_length ("group1", "margin-left", 96.,
		 st_theme_node_get_margin (group1, ST_SIDE_LEFT));
}

static void
test_classes (void)
{
  test = "classes";
  /* .special-text class overrides size and style;
   * the StBin.special-text selector doesn't match */
  assert_font (text1, "text1", "sans-serif Italic 32px");
}

static void
test_type_inheritance (void)
{
  test = "type_inheritance";
  /* From StBin element selector */
  assert_length ("button", "padding-top", 10.,
		 st_theme_node_get_padding (button, ST_SIDE_TOP));
  /* From StButton element selector */
  assert_length ("button", "padding-right", 20.,
		 st_theme_node_get_padding (button, ST_SIDE_RIGHT));
}

static void
test_adjacent_selector (void)
{
  test = "adjacent_selector";
  /* #group1 > #text1 matches text1 */
  assert_foreground_color (text1, "text1", "#00ff00ff");
  /* stage > #text2 doesn't match text2 */
  assert_foreground_color (text2, "text2", "#000000ff");
}

static void
test_padding (void)
{
  test = "padding";
  /* Test that a 4-sided padding property assigns the right paddings to
   * all sides */
  assert_length ("group2", "padding-top", 1.,
		 st_theme_node_get_padding (group2, ST_SIDE_TOP));
  assert_length ("group2", "padding-right", 2.,
		 st_theme_node_get_padding (group2, ST_SIDE_RIGHT));
  assert_length ("group2", "padding-bottom", 3.,
		 st_theme_node_get_padding (group2, ST_SIDE_BOTTOM));
  assert_length ("group2", "padding-left", 4.,
		 st_theme_node_get_padding (group2, ST_SIDE_LEFT));
}

static void
test_margin (void)
{
  test = "margin";
  /* Test that a 4-sided margin property assigns the right margin to
   * all sides */
  assert_length ("group2", "margin-top", 1.,
		 st_theme_node_get_margin (group2, ST_SIDE_TOP));
  assert_length ("group2", "margin-right", 2.,
		 st_theme_node_get_margin (group2, ST_SIDE_RIGHT));
  assert_length ("group2", "margin-bottom", 3.,
		 st_theme_node_get_margin (group2, ST_SIDE_BOTTOM));
  assert_length ("group2", "margin-left", 4.,
		 st_theme_node_get_margin (group2, ST_SIDE_LEFT));

  /* Test that a 3-sided margin property assigns the right margin to
   * all sides */
  assert_length ("group4", "margin-top", 1.,
     st_theme_node_get_margin (group4, ST_SIDE_TOP));
  assert_length ("group4", "margin-right", 2.,
     st_theme_node_get_margin (group4, ST_SIDE_RIGHT));
  assert_length ("group4", "margin-bottom", 3.,
     st_theme_node_get_margin (group4, ST_SIDE_BOTTOM));
  assert_length ("group4", "margin-left", 2.,
     st_theme_node_get_margin (group4, ST_SIDE_LEFT));

  /* Test that a 2-sided margin property assigns the right margin to
   * all sides */
  assert_length ("group5", "margin-top", 1.,
     st_theme_node_get_margin (group5, ST_SIDE_TOP));
  assert_length ("group5", "margin-right", 2.,
     st_theme_node_get_margin (group5, ST_SIDE_RIGHT));
  assert_length ("group5", "margin-bottom", 1.,
     st_theme_node_get_margin (group5, ST_SIDE_BOTTOM));
  assert_length ("group5", "margin-left", 2.,
     st_theme_node_get_margin (group5, ST_SIDE_LEFT));

  /* Test that all sides have a margin of 0 when not specified */
  assert_length ("group6", "margin-top", 0.,
     st_theme_node_get_margin (group6, ST_SIDE_TOP));
  assert_length ("group6", "margin-right", 0.,
     st_theme_node_get_margin (group6, ST_SIDE_RIGHT));
  assert_length ("group6", "margin-bottom", 0.,
     st_theme_node_get_margin (group6, ST_SIDE_BOTTOM));
  assert_length ("group6", "margin-left", 0.,
     st_theme_node_get_margin (group6, ST_SIDE_LEFT));
}

static void
test_border (void)
{
  test = "border";

  /* group2 is defined as having a thin black border along the top three
   * sides with rounded joins, then a square-joined green border at the
   * bottom
   */

  assert_length ("group2", "border-top-width", 2.,
		 st_theme_node_get_border_width (group2, ST_SIDE_TOP));
  assert_length ("group2", "border-right-width", 2.,
		 st_theme_node_get_border_width (group2, ST_SIDE_RIGHT));
  assert_length ("group2", "border-bottom-width", 5.,
		 st_theme_node_get_border_width (group2, ST_SIDE_BOTTOM));
  assert_length ("group2", "border-left-width", 2.,
		 st_theme_node_get_border_width (group2, ST_SIDE_LEFT));

  assert_border_color (group2, "group2", ST_SIDE_TOP,    "#000000ff");
  assert_border_color (group2, "group2", ST_SIDE_RIGHT,  "#000000ff");
  assert_border_color (group2, "group2", ST_SIDE_BOTTOM, "#0000ffff");
  assert_border_color (group2, "group2", ST_SIDE_LEFT,   "#000000ff");

  assert_length ("group2", "border-radius-topleft", 10.,
		 st_theme_node_get_border_radius (group2, ST_CORNER_TOPLEFT));
  assert_length ("group2", "border-radius-topright", 10.,
		 st_theme_node_get_border_radius (group2, ST_CORNER_TOPRIGHT));
  assert_length ("group2", "border-radius-bottomright", 0.,
		 st_theme_node_get_border_radius (group2, ST_CORNER_BOTTOMRIGHT));
  assert_length ("group2", "border-radius-bottomleft", 0.,
		 st_theme_node_get_border_radius (group2, ST_CORNER_BOTTOMLEFT));
}

static void
test_background (void)
{
  test = "background";
  /* group1 has a background: shortcut property setting color and image */
  assert_background_color (group1, "group1", "#ff0000ff");
  assert_background_image (group1, "group1", "some-background.png");
  /* text1 inherits the background image but not the color */
  assert_background_color (text1,  "text1",  "#00000000");
  assert_background_image (text1,  "text1",  "some-background.png");
  /* text2 inherits both, but then background: none overrides both */
  assert_background_color (text2,  "text2",  "#00000000");
  assert_background_image (text2,  "text2",  NULL);
  /* background-image property */
  assert_background_image (group2, "group2", "other-background.png");
}

static void
test_font (void)
{
  test = "font";
  /* font specified with font: */
  assert_font (group2, "group2", "serif Italic 12px");
  /* text3 inherits and overrides individually properties */
  assert_font (text3,  "text3",  "serif Bold Oblique Small-Caps 24px");
}

static void
test_font_features (void)
{
  test = "font_features";
  /* group1 has font-feature-settings: "tnum" */
  assert_font_features (group1, "group1", "\"tnum\"");
  /* text2 should inherit from group1 */
  assert_font_features (text2,  "text2", "\"tnum\"");
  /* group2 has font-feature-settings: "tnum", "zero" */
  assert_font_features (group2, "group2", "\"tnum\", \"zero\"");
  /* text3 should inherit from group2 using the inherit keyword */
  assert_font_features (text3,  "text3",  "\"tnum\", \"zero\"");
  /* text4 has font-feature-settings: normal */
  assert_font_features (text4,  "text4",  NULL);
}

static void
test_pseudo_class (void)
{
  StWidget *label;
  StThemeNode *labelNode;

  test = "pseudo_class";
  /* text4 has :visited and :hover pseudo-classes, so should pick up both of these */
  assert_foreground_color (text4,   "text4",  "#888888ff");
  assert_text_decoration  (text4,   "text4",  ST_TEXT_DECORATION_UNDERLINE);
  /* :hover pseudo-class matches, but class doesn't match */
  assert_text_decoration  (group3,  "group3", 0);

  /* Test the StWidget add/remove pseudo_class interfaces */
  label = st_label_new ("foo");
  clutter_actor_add_child (stage, CLUTTER_ACTOR (label));

  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#000000ff");
  assert_text_decoration  (labelNode, "label", 0);
  assert_length ("label", "border-width", 0.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_add_style_pseudo_class (label, "visited");
  g_assert (st_widget_has_style_pseudo_class (label, "visited"));
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#888888ff");
  assert_text_decoration  (labelNode, "label", 0);
  assert_length ("label", "border-width", 0.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_add_style_pseudo_class (label, "hover");
  g_assert (st_widget_has_style_pseudo_class (label, "hover"));
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#888888ff");
  assert_text_decoration  (labelNode, "label", ST_TEXT_DECORATION_UNDERLINE);
  assert_length ("label", "border-width", 0.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_remove_style_pseudo_class (label, "visited");
  g_assert (!st_widget_has_style_pseudo_class (label, "visited"));
  g_assert (st_widget_has_style_pseudo_class (label, "hover"));
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#000000ff");
  assert_text_decoration  (labelNode, "label", ST_TEXT_DECORATION_UNDERLINE);
  assert_length ("label", "border-width", 0.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_add_style_pseudo_class (label, "boxed");
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#000000ff");
  assert_text_decoration  (labelNode, "label", ST_TEXT_DECORATION_UNDERLINE);
  assert_length ("label", "border-width", 1.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_remove_style_pseudo_class (label, "hover");
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#000000ff");
  assert_text_decoration  (labelNode, "label", 0);
  assert_length ("label", "border-width", 1.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  st_widget_remove_style_pseudo_class (label, "boxed");
  g_assert (!st_widget_has_style_pseudo_class (label, "boxed"));
  g_assert (st_widget_has_style_pseudo_class (label, "insensitive"));
  labelNode = st_widget_get_theme_node (label);
  assert_foreground_color (labelNode, "label", "#000000ff");
  assert_text_decoration  (labelNode, "label", 0);
  assert_length ("label", "border-width", 0.,
                 st_theme_node_get_border_width (labelNode, ST_SIDE_TOP));

  clutter_actor_set_reactive (CLUTTER_ACTOR (label), TRUE);
  g_assert (st_widget_get_style_pseudo_class (label) == NULL);
}

static void
test_inline_style (void)
{
  test = "inline_style";
  /* These properties come from the inline-style specified when creating the node */
  assert_foreground_color (text3,   "text3",  "#0000ffff");
  assert_length ("text3", "padding-bottom", 12.,
                 st_theme_node_get_padding (text3, ST_SIDE_BOTTOM));
}

static void
count_restyle (StWidget *widget,
               int      *count)
{
  (*count)++;
}

static void
assert_restyles (const char *description,
                 int        *count,
                 int         expected)
{
  if (*count != expected)
    {
      g_print ("%s: %s: expected %d restyles, got %d\n", test, description, expected, *count);
      fail = TRUE;
    }
  *count = 0;
}

/* A scroll bar's handle keeps to the theme's min-size, read again when its
 * style changes (it's kept between allocations) */
static void
test_scroll_bar_sizes (void)
{
  StAdjustment *adjustment = st_adjustment_new (NULL, 0, 0, 1000, 1, 10, 10);
  StWidget *bar = g_object_new (ST_TYPE_SCROLL_BAR,
                                "adjustment", adjustment,
                                "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                "style-class", "restyle-bar",
                                NULL);
  ClutterActor *handle;
  ClutterActorBox box = { 0, 0, 10, 400 };
  const float expected[] = { 40, 60, 40 };

  test = "scroll bar sizes";
  clutter_actor_add_child (stage, CLUTTER_ACTOR (bar));
  /* The trough, then the handle */
  handle = clutter_actor_get_child_at_index (CLUTTER_ACTOR (bar), 1);
  for (guint i = 0; i < G_N_ELEMENTS (expected); i++)
    {
      if (i == 1)
        st_widget_add_style_pseudo_class (bar, "hover");
      else if (i == 2)
        st_widget_remove_style_pseudo_class (bar, "hover");
      st_widget_ensure_style (bar);
      /* A new box, so the allocation runs (the handle is min-size high in any) */
      box.y2 = 400 + i;
      clutter_actor_allocate (CLUTTER_ACTOR (bar), &box);
      if (fabsf (clutter_actor_get_height (handle) - expected[i]) > 0.5f)
        {
          g_print ("%s: step %u, the handle is %g high, not %g\n", test, i,
                   clutter_actor_get_height (handle), expected[i]);
          fail = TRUE;
        }
    }
  clutter_actor_destroy (CLUTTER_ACTOR (bar));
  g_object_unref (adjustment);
}

/* A widget's own change restyles a descendant exactly when the descendant
 * can tell: by a selector naming the widget in an ancestor position, or by
 * a value it inherits. Anything else leaves the descendants' nodes alone. */
static void
test_restyle (void)
{
  StWidget *parent = g_object_new (ST_TYPE_BIN, "style-class", "restyle-parent", NULL);
  StWidget *child = g_object_new (ST_TYPE_BIN, "style-class", "restyle-child", NULL);
  StWidget *grandchild = g_object_new (ST_TYPE_WIDGET, NULL);
  StThemeNode *child_node;
  int child_restyles = 0, grandchild_restyles = 0;

  test = "restyle";
  st_bin_set_child (ST_BIN (parent), CLUTTER_ACTOR (child));
  st_bin_set_child (ST_BIN (child), CLUTTER_ACTOR (grandchild));
  clutter_actor_add_child (stage, CLUTTER_ACTOR (parent));
  g_signal_connect (child, "style-changed", G_CALLBACK (count_restyle), &child_restyles);
  g_signal_connect (grandchild, "style-changed", G_CALLBACK (count_restyle), &grandchild_restyles);
  g_assert (clutter_actor_is_mapped (CLUTTER_ACTOR (grandchild)));

  assert_foreground_color (st_widget_get_theme_node (child), "child", "#000000ff");
  child_node = st_widget_peek_theme_node (child);

  /* No selector names the class: below the parent, nothing changes */
  st_widget_add_style_pseudo_class (parent, "unused");
  st_widget_add_style_class_name (parent, "unused");
  if (st_widget_peek_theme_node (child) != child_node)
    {
      g_print ("%s: an unused pseudo class or class on the parent gave the child a new node\n", test);
      fail = TRUE;
    }
  assert_restyles ("unused pseudo class and class, child", &child_restyles, 0);
  assert_restyles ("unused pseudo class and class, grandchild", &grandchild_restyles, 0);

  /* A descendant selector naming the parent's pseudo class */
  st_widget_add_style_pseudo_class (parent, "hover");
  assert_foreground_color (st_widget_get_theme_node (child), "hovered parent's child", "#00ff00ff");
  assert_foreground_color (st_widget_get_theme_node (grandchild), "hovered parent's grandchild", "#00ff00ff");
  assert_restyles ("hover, child", &child_restyles, 1);
  assert_restyles ("hover, grandchild", &grandchild_restyles, 1);

  st_widget_remove_style_pseudo_class (parent, "unused");
  assert_foreground_color (st_widget_get_theme_node (child), "child after unused went", "#00ff00ff");
  assert_restyles ("unused gone, child", &child_restyles, 0);

  st_widget_remove_style_pseudo_class (parent, "hover");
  assert_foreground_color (st_widget_get_theme_node (child), "unhovered parent's child", "#000000ff");
  assert_restyles ("hover gone, child", &child_restyles, 1);

  /* A child combinator */
  st_widget_add_style_pseudo_class (parent, "checked");
  assert_foreground_color (st_widget_get_theme_node (child), "checked parent's child", "#ff00ffff");
  assert_foreground_color (st_widget_get_theme_node (grandchild), "checked parent's grandchild", "#ff00ffff");
  st_widget_remove_style_pseudo_class (parent, "checked");

  /* An inherited value of the parent's own */
  st_widget_add_style_pseudo_class (parent, "focus");
  assert_foreground_color (st_widget_get_theme_node (parent), "focused parent", "#0000ffff");
  assert_foreground_color (st_widget_get_theme_node (grandchild), "focused parent's grandchild", "#0000ffff");
  st_widget_remove_style_pseudo_class (parent, "focus");
  assert_foreground_color (st_widget_get_theme_node (grandchild), "unfocused parent's grandchild", "#000000ff");
  child_restyles = grandchild_restyles = 0;

  /* An unused change while hidden: shown, the descendants keep their nodes */
  clutter_actor_hide (CLUTTER_ACTOR (parent));
  st_widget_add_style_pseudo_class (parent, "unused");
  clutter_actor_show (CLUTTER_ACTOR (parent));
  if (st_widget_peek_theme_node (child) != child_node)
    {
      g_print ("%s: an unused pseudo class on a hidden parent gave the child a new node\n", test);
      fail = TRUE;
    }
  assert_restyles ("shown after an unused change, child", &child_restyles, 0);
  st_widget_remove_style_pseudo_class (parent, "unused");
  child_restyles = grandchild_restyles = 0;

  /* Changed while hidden: shown, each descendant restyles once, to the new style */
  clutter_actor_hide (CLUTTER_ACTOR (parent));
  st_widget_add_style_pseudo_class (parent, "hover");
  clutter_actor_show (CLUTTER_ACTOR (parent));
  assert_foreground_color (st_widget_get_theme_node (child), "child shown under a hovered parent", "#00ff00ff");
  assert_foreground_color (st_widget_get_theme_node (grandchild), "grandchild shown under a hovered parent",
                           "#00ff00ff");
  assert_restyles ("shown, child", &child_restyles, 1);
  assert_restyles ("shown, grandchild", &grandchild_restyles, 1);

  clutter_actor_destroy (CLUTTER_ACTOR (parent));
}

/* A hidden widget told its style changed restyles once when it's shown,
 * whatever its node, as GNOME's did: subclasses read the style there */
static void
test_hidden_restyle (void)
{
  StWidget *leaf = g_object_new (ST_TYPE_WIDGET, "style-class", "restyle-child", NULL);
  StWidget *bin = g_object_new (ST_TYPE_BIN, "style-class", "restyle-parent", NULL);
  StWidget *inner = g_object_new (ST_TYPE_WIDGET, NULL);
  int leaf_restyles = 0, bin_restyles = 0, inner_restyles = 0;

  test = "hidden restyle";
  st_bin_set_child (ST_BIN (bin), CLUTTER_ACTOR (inner));
  clutter_actor_add_child (stage, CLUTTER_ACTOR (leaf));
  clutter_actor_add_child (stage, CLUTTER_ACTOR (bin));
  g_signal_connect (leaf, "style-changed", G_CALLBACK (count_restyle), &leaf_restyles);
  g_signal_connect (bin, "style-changed", G_CALLBACK (count_restyle), &bin_restyles);
  g_signal_connect (inner, "style-changed", G_CALLBACK (count_restyle), &inner_restyles);

  clutter_actor_hide (CLUTTER_ACTOR (leaf));
  clutter_actor_hide (CLUTTER_ACTOR (bin));
  st_widget_style_changed (leaf);
  st_widget_style_changed (bin);
  clutter_actor_show (CLUTTER_ACTOR (leaf));
  clutter_actor_show (CLUTTER_ACTOR (bin));
  assert_restyles ("shown, a widget with no St child", &leaf_restyles, 1);
  assert_restyles ("shown, a widget with an St child", &bin_restyles, 1);
  assert_restyles ("shown, the St child, whose style can't change", &inner_restyles, 0);

  /* Off stage, there's no style to read: ensuring it waits for a stage */
  clutter_actor_remove_child (stage, CLUTTER_ACTOR (g_object_ref (leaf)));
  st_widget_style_changed (leaf);
  st_widget_ensure_style (leaf);
  clutter_actor_add_child (stage, CLUTTER_ACTOR (leaf));
  g_object_unref (leaf);
  assert_foreground_color (st_widget_get_theme_node (leaf), "leaf back on stage", "#000000ff");
  assert_restyles ("back on stage, the leaf", &leaf_restyles, 1);

  clutter_actor_destroy (CLUTTER_ACTOR (leaf));
  clutter_actor_destroy (CLUTTER_ACTOR (bin));
}

static void
assert_label_color (StButton   *button,
                    const char *description)
{
  ClutterActor *label = st_bin_get_child (ST_BIN (button));
  CoglColor color;
  g_autofree char *value = NULL;

  /* The text colour goes into Pango attributes; the cursor takes the same */
  clutter_text_get_cursor_color (CLUTTER_TEXT (label), &color);
  value = cogl_color_to_string (&color);
  if (strcmp (value, "#ff0000ff") != 0)
    {
      g_print ("%s: %s: the label is %s, not the button's #ff0000ff\n", test, description, value);
      fail = TRUE;
    }
}

/* A label replacing a button's icon takes the button's text style, shown or
 * hidden */
static void
test_button_label (void)
{
  StButton *button = ST_BUTTON (g_object_new (ST_TYPE_BUTTON, "style-class", "restyle-button", NULL));

  test = "button label";
  st_button_set_icon_name (button, "edit-find-symbolic");
  clutter_actor_add_child (stage, CLUTTER_ACTOR (button));
  st_widget_ensure_style (ST_WIDGET (button));

  clutter_actor_hide (CLUTTER_ACTOR (button));
  st_button_set_label (button, "Hidden");
  clutter_actor_show (CLUTTER_ACTOR (button));
  assert_label_color (button, "set while hidden");

  st_button_set_icon_name (button, "edit-find-symbolic");
  st_button_set_label (button, "Shown");
  assert_label_color (button, "set while shown");

  clutter_actor_destroy (CLUTTER_ACTOR (button));
}

/* A widget moved inside a non-St actor reaches no parent_set of its own: it
 * takes its new parent's style when it maps, or, hidden, when the new parent
 * restyles */
static void
test_moved_restyle (void)
{
  StWidget *a = g_object_new (ST_TYPE_BIN, "style-class", "restyle-parent", NULL);
  StWidget *b = g_object_new (ST_TYPE_BIN, "style-class", "restyle-other", NULL);
  StWidget *c = g_object_new (ST_TYPE_BIN, "style-class", "restyle-other", NULL);
  ClutterActor *holder = clutter_actor_new ();
  StWidget *shown = g_object_new (ST_TYPE_WIDGET, "style-class", "restyle-child", NULL);
  StWidget *hidden = g_object_new (ST_TYPE_WIDGET, "style-class", "restyle-child", NULL);

  test = "moved restyle";
  clutter_actor_add_child (holder, CLUTTER_ACTOR (shown));
  clutter_actor_add_child (holder, CLUTTER_ACTOR (hidden));
  clutter_actor_hide (CLUTTER_ACTOR (hidden));
  st_bin_set_child (ST_BIN (a), holder);
  clutter_actor_add_child (stage, CLUTTER_ACTOR (a));
  clutter_actor_add_child (stage, CLUTTER_ACTOR (b));
  clutter_actor_add_child (stage, CLUTTER_ACTOR (c));
  assert_foreground_color (st_widget_get_theme_node (shown), "shown under a", "#000000ff");
  assert_foreground_color (st_widget_get_theme_node (hidden), "hidden under a", "#000000ff");

  /* Into a shown parent with no change of its own */
  g_object_ref (holder);
  st_bin_set_child (ST_BIN (a), NULL);
  st_bin_set_child (ST_BIN (b), holder);
  assert_foreground_color (st_widget_get_theme_node (shown), "shown moved under b", "#00ffffff");

  /* Into a hidden parent that changes before it's shown: the hidden widget
   * still holds its node from a */
  clutter_actor_hide (CLUTTER_ACTOR (c));
  st_bin_set_child (ST_BIN (b), NULL);
  st_bin_set_child (ST_BIN (c), holder);
  g_object_unref (holder);
  st_widget_add_style_pseudo_class (c, "unused");
  clutter_actor_show (CLUTTER_ACTOR (c));
  assert_foreground_color (st_widget_get_theme_node (hidden), "hidden moved under c", "#00ffffff");

  clutter_actor_destroy (CLUTTER_ACTOR (a));
  clutter_actor_destroy (CLUTTER_ACTOR (b));
  clutter_actor_destroy (CLUTTER_ACTOR (c));
}

G_MODULE_EXPORT const char *
g_module_check_init (GModule *module)
{
  g_autofree char *dir = g_path_get_dirname (g_module_name (module));

  css_file = g_file_new_build_filename (dir, "theme.css", NULL);
  return NULL;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterStage *shell_stage = shell_global_get_stage (shell_global_get ());
  ClutterSettings *settings =
    clutter_context_get_settings (clutter_actor_get_context (CLUTTER_ACTOR (shell_stage)));
  StThemeContext *theme_context = st_theme_context_get_for_stage (shell_stage);
  StTheme *current = st_theme_context_get_theme (theme_context);
  g_autoptr (StTheme) shell_theme = current ? g_object_ref (current) : NULL;
  PangoFontDescription *shell_font = pango_font_description_copy (st_theme_context_get_font (theme_context));
  PangoFontDescription *font_desc;
  StTheme *theme;
  int shell_dpi;

  stage = CLUTTER_ACTOR (shell_stage);

  /* The expected lengths assume the default resolution */
  g_object_get (settings, "font-dpi", &shell_dpi, NULL);
  g_object_set (settings, "font-dpi", -1, NULL);

  theme = st_theme_new (css_file, NULL, NULL);
  st_theme_context_set_theme (theme_context, theme);

  font_desc = pango_font_description_from_string ("sans-serif 12");
  st_theme_context_set_font (theme_context, font_desc);
  pango_font_description_free (font_desc);

  root = st_theme_context_get_root_node (theme_context);
  group1 = st_theme_node_new (theme_context, root, NULL,
                              CLUTTER_TYPE_ACTOR, "group1", NULL, NULL, NULL);
  text1 = st_theme_node_new  (theme_context, group1, NULL,
                              CLUTTER_TYPE_TEXT, "text1", "special-text", NULL, NULL);
  text2 = st_theme_node_new  (theme_context, group1, NULL,
                              CLUTTER_TYPE_TEXT, "text2", NULL, NULL, NULL);
  group2 = st_theme_node_new (theme_context, root, NULL,
                              CLUTTER_TYPE_ACTOR, "group2", NULL, NULL, NULL);
  group4 = st_theme_node_new (theme_context, root, NULL,
                              CLUTTER_TYPE_ACTOR, "group4", NULL, NULL, NULL);
  group5 = st_theme_node_new (theme_context, root, NULL,
                              CLUTTER_TYPE_ACTOR, "group5", NULL, NULL, NULL);
  group6 = st_theme_node_new (theme_context, root, NULL,
                              CLUTTER_TYPE_ACTOR, "group6", NULL, NULL, NULL);
  text3 = st_theme_node_new  (theme_context, group2, NULL,
                              CLUTTER_TYPE_TEXT, "text3", NULL, NULL,
                              "color: #0000ff; padding-bottom: 12px;");
  text4 = st_theme_node_new  (theme_context, group2, NULL,
                              CLUTTER_TYPE_TEXT, "text4", NULL, "visited hover", NULL);
  group3 = st_theme_node_new (theme_context, group2, NULL,
                              CLUTTER_TYPE_ACTOR, "group3", NULL, "hover", NULL);
  button = st_theme_node_new (theme_context, root, NULL,
                              ST_TYPE_BUTTON, "button", NULL, NULL, NULL);

  test_defaults ();
  test_lengths ();
  test_classes ();
  test_type_inheritance ();
  test_adjacent_selector ();
  test_padding ();
  test_margin ();
  test_border ();
  test_background ();
  test_font ();
  test_font_features ();
  test_pseudo_class ();
  test_inline_style ();
  test_restyle ();
  test_scroll_bar_sizes ();
  test_hidden_restyle ();
  test_button_label ();
  test_moved_restyle ();

  g_object_unref (button);
  g_object_unref (group1);
  g_object_unref (group2);
  g_object_unref (group3);
  g_object_unref (group4);
  g_object_unref (group5);
  g_object_unref (group6);
  g_object_unref (text1);
  g_object_unref (text2);
  g_object_unref (text3);
  g_object_unref (text4);
  g_object_unref (theme);

  st_theme_context_set_theme (theme_context, shell_theme);
  st_theme_context_set_font (theme_context, shell_font);
  pango_font_description_free (shell_font);
  g_object_set (settings, "font-dpi", shell_dpi, NULL);
  g_clear_object (&css_file);

  if (fail)
    return test_fail (error, "St's CSS tests failed (the log names each mismatch)");
  return TRUE;
}
