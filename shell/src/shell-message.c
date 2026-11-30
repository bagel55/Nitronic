/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Messages: notification banners and list entries, and media player
 * controls. A message has a header (source icon and name, time, expand
 * and close buttons), an icon, a title, a body with clickable links that
 * expands to more lines, and an optional action area.
 */

#include "config.h"

#include <string.h>

#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-message.h"
#include "shell-message-private.h"
#include "shell-session-mode.h"

#define MAX_NOTIFICATION_BUTTONS 3
#define ANIMATION_TIME 200
#define DEFAULT_EXPAND_LINES 6
#define MAX_TITLE_LENGTH 150
#define MAX_BODY_LENGTH 850

/* Text helpers */

/**
 * shell_util_fix_markup:
 * @text: text that may contain markup
 * @allow_markup: whether to keep the markup Notifications allow
 *
 * Keeps &amp;, &quot;, &apos;, &lt;, &gt;, <b>, <i> and <u> if
 * @allow_markup and the result parses, and escapes everything else.
 *
 * Returns: (transfer full): the text, as markup
 */
char *
shell_util_fix_markup (const char *text,
                       gboolean    allow_markup)
{
  if (!text)
    return g_strdup ("");

  if (allow_markup)
    {
      static GRegex *ampersands = NULL;
      static GRegex *tags = NULL;
      g_autofree char *escaped_ampersands = NULL;
      g_autofree char *escaped = NULL;

      if (!ampersands)
        {
          ampersands = g_regex_new ("&(?!amp;|quot;|apos;|lt;|gt;)", G_REGEX_OPTIMIZE, 0, NULL);
          tags = g_regex_new ("<(?!/?[biu]>)", G_REGEX_OPTIMIZE, 0, NULL);
        }

      escaped_ampersands = g_regex_replace_literal (ampersands, text, -1, 0, "&amp;", 0, NULL);
      escaped = escaped_ampersands
        ? g_regex_replace_literal (tags, escaped_ampersands, -1, 0, "&lt;", 0, NULL)
        : NULL;

      if (escaped && pango_parse_markup (escaped, -1, 0, NULL, NULL, NULL, NULL))
        return g_steal_pointer (&escaped);
    }

  return g_markup_escape_text (text, -1);
}

/* http://daringfireball.net/2010/07/improved_regex_for_matching_urls */
GArray *
_shell_message_find_urls (const char *text)
{
  static GRegex *regex = NULL;
  g_autoptr (GMatchInfo) match = NULL;
  GArray *urls = g_array_new (FALSE, FALSE, sizeof (ShellUrlMatch));

  if (!regex)
    {
      const char *balanced_parens = "\\([^\\s()<>]+\\)";
      const char *leading_junk = "[\\s`(\\[{'\"<\\x{00AB}\\x{201C}\\x{2018}]";
      const char *not_trailing_junk =
        "[^\\s`!()\\[\\]{};:'\".,<>?\\x{00AB}\\x{00BB}\\x{200E}\\x{200F}"
        "\\x{201C}\\x{201D}\\x{2018}\\x{2019}\\x{202A}\\x{202C}]";
      g_autofree char *pattern =
        g_strdup_printf ("(^|%s)("
                         "(?:(?:http|https|ftp)://|www\\d{0,3}[.]|([a-z0-9\\-]+[.])+[a-z]{2,4}/)"
                         "(?:[^\\s()<>]+|%s)+"
                         "(?:%s|%s)"
                         ")",
                         leading_junk, balanced_parens, balanced_parens, not_trailing_junk);

      regex = g_regex_new (pattern, G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, NULL);
    }

  if (!text || !regex)
    return urls;

  g_regex_match (regex, text, 0, &match);
  while (g_match_info_matches (match))
    {
      ShellUrlMatch url;

      if (g_match_info_fetch_pos (match, 2, &url.start, &url.end))
        g_array_append_val (urls, url);
      g_match_info_next (match, NULL);
    }

  return urls;
}

/* Cuts to at most @limit grapheme clusters */
static char *
limit_string (const char *text,
              int         limit)
{
  g_autofree PangoLogAttr *attrs = NULL;
  int n_chars = g_utf8_strlen (text, -1);
  int graphemes = 0;
  int i;

  attrs = g_new0 (PangoLogAttr, n_chars + 1);
  pango_get_log_attrs (text, strlen (text), -1, NULL, attrs, n_chars + 1);

  for (i = 0; i < n_chars; i++)
    {
      if (attrs[i].is_cursor_position)
        {
          if (graphemes == limit)
            return g_utf8_substring (text, 0, i);
          graphemes++;
        }
    }

  return g_strdup (text);
}

static char *
newlines_to_spaces (const char *text)
{
  char *result = g_strdup (text);
  char *p;

  for (p = result; *p; p++)
    {
      if (*p == '\n')
        *p = ' ';
    }

  return result;
}

static char *
format_time_span (GDateTime *datetime)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  GTimeSpan timespan = g_date_time_difference (now, datetime);
  gint64 minutes_ago = timespan / G_TIME_SPAN_MINUTE;
  gint64 hours_ago = timespan / G_TIME_SPAN_HOUR;
  gint64 days_ago = timespan / G_TIME_SPAN_DAY;
  gint64 weeks_ago = days_ago / 7;
  gint64 months_ago = days_ago / 30;
  gint64 years_ago = weeks_ago / 52;

  if (minutes_ago < 5)
    return g_strdup (_("Just now"));
  if (hours_ago < 1)
    return g_strdup_printf (ngettext ("%d minute ago", "%d minutes ago", minutes_ago),
                            (int) minutes_ago);
  if (days_ago < 1)
    return g_strdup_printf (ngettext ("%d hour ago", "%d hours ago", hours_ago), (int) hours_ago);
  if (days_ago < 2)
    return g_strdup (_("Yesterday"));
  if (days_ago < 15)
    return g_strdup_printf (ngettext ("%d day ago", "%d days ago", days_ago), (int) days_ago);
  if (weeks_ago < 8)
    return g_strdup_printf (ngettext ("%d week ago", "%d weeks ago", weeks_ago), (int) weeks_ago);
  if (years_ago < 1)
    return g_strdup_printf (ngettext ("%d month ago", "%d months ago", months_ago),
                            (int) months_ago);

  return g_strdup_printf (ngettext ("%d year ago", "%d years ago", years_ago), (int) years_ago);
}

/* ShellScaleLayout: a bin whose size follows its container's scale */

struct _ShellScaleLayout
{
  ClutterBinLayout parent_instance;

  ClutterActor *container; /* weak */
  gboolean scaling_enabled;
};

G_DEFINE_FINAL_TYPE (ShellScaleLayout, shell_scale_layout, CLUTTER_TYPE_BIN_LAYOUT)

enum
{
  SCALE_PROP_0,
  SCALE_PROP_SCALING_ENABLED,
};

static void
shell_scale_layout_set_container (ClutterLayoutManager *manager,
                                  ClutterActor         *container)
{
  ShellScaleLayout *self = SHELL_SCALE_LAYOUT (manager);

  if (self->container == container)
    return;

  if (self->container)
    g_signal_handlers_disconnect_by_data (self->container, self);
  g_set_weak_pointer (&self->container, container);

  if (container)
    {
      g_signal_connect_swapped (container, "notify::scale-x",
                                G_CALLBACK (clutter_layout_manager_layout_changed), self);
      g_signal_connect_swapped (container, "notify::scale-y",
                                G_CALLBACK (clutter_layout_manager_layout_changed), self);
    }

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_scale_layout_parent_class)->set_container (manager, container);
}

static void
shell_scale_layout_get_preferred_width (ClutterLayoutManager *manager,
                                        ClutterActor         *container,
                                        float                 for_height,
                                        float                *min,
                                        float                *nat)
{
  ShellScaleLayout *self = SHELL_SCALE_LAYOUT (manager);

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_scale_layout_parent_class)->get_preferred_width (manager, container,
                                                                                     for_height, min, nat);
  if (self->scaling_enabled)
    {
      double scale_x, scale_y;

      clutter_actor_get_scale (container, &scale_x, &scale_y);
      if (min)
        *min = floorf (*min * scale_x);
      if (nat)
        *nat = floorf (*nat * scale_x);
    }
}

static void
shell_scale_layout_get_preferred_height (ClutterLayoutManager *manager,
                                         ClutterActor         *container,
                                         float                 for_width,
                                         float                *min,
                                         float                *nat)
{
  ShellScaleLayout *self = SHELL_SCALE_LAYOUT (manager);

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_scale_layout_parent_class)->get_preferred_height (manager, container,
                                                                                      for_width, min, nat);
  if (self->scaling_enabled)
    {
      double scale_x, scale_y;

      clutter_actor_get_scale (container, &scale_x, &scale_y);
      if (min)
        *min = floorf (*min * scale_y);
      if (nat)
        *nat = floorf (*nat * scale_y);
    }
}

static void
shell_scale_layout_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case SCALE_PROP_SCALING_ENABLED:
      shell_scale_layout_set_scaling_enabled (SHELL_SCALE_LAYOUT (object), g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_scale_layout_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  switch (prop_id)
    {
    case SCALE_PROP_SCALING_ENABLED:
      g_value_set_boolean (value, SHELL_SCALE_LAYOUT (object)->scaling_enabled);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_scale_layout_dispose (GObject *object)
{
  ShellScaleLayout *self = SHELL_SCALE_LAYOUT (object);

  if (self->container)
    g_signal_handlers_disconnect_by_data (self->container, self);
  g_clear_weak_pointer (&self->container);

  G_OBJECT_CLASS (shell_scale_layout_parent_class)->dispose (object);
}

static void
shell_scale_layout_class_init (ShellScaleLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->dispose = shell_scale_layout_dispose;
  object_class->set_property = shell_scale_layout_set_property;
  object_class->get_property = shell_scale_layout_get_property;

  layout_class->set_container = shell_scale_layout_set_container;
  layout_class->get_preferred_width = shell_scale_layout_get_preferred_width;
  layout_class->get_preferred_height = shell_scale_layout_get_preferred_height;

  g_object_class_install_property (object_class, SCALE_PROP_SCALING_ENABLED,
    g_param_spec_boolean ("scaling-enabled", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
}

static void
shell_scale_layout_init (ShellScaleLayout *self)
{
  self->scaling_enabled = TRUE;
}

/**
 * shell_scale_layout_new:
 *
 * Returns: (transfer floating): a new #ShellScaleLayout
 */
ShellScaleLayout *
shell_scale_layout_new (void)
{
  return g_object_new (SHELL_TYPE_SCALE_LAYOUT, NULL);
}

gboolean
shell_scale_layout_get_scaling_enabled (ShellScaleLayout *self)
{
  return self->scaling_enabled;
}

void
shell_scale_layout_set_scaling_enabled (ShellScaleLayout *self,
                                        gboolean          enabled)
{
  enabled = !!enabled;
  if (self->scaling_enabled == enabled)
    return;

  self->scaling_enabled = enabled;
  g_object_notify (G_OBJECT (self), "scaling-enabled");
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

/* LabelExpanderLayout: grows a label from one line to a few */

#define SHELL_TYPE_LABEL_EXPANDER_LAYOUT (shell_label_expander_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellLabelExpanderLayout, shell_label_expander_layout,
                      SHELL, LABEL_EXPANDER_LAYOUT, ClutterBinLayout)

struct _ShellLabelExpanderLayout
{
  ClutterBinLayout parent_instance;

  double expansion;
  int expand_lines;
};

G_DEFINE_FINAL_TYPE (ShellLabelExpanderLayout, shell_label_expander_layout, CLUTTER_TYPE_BIN_LAYOUT)

enum
{
  EXPANDER_PROP_0,
  EXPANDER_PROP_EXPANSION,
};

static void
shell_label_expander_layout_get_preferred_height (ClutterLayoutManager *manager,
                                                  ClutterActor         *container,
                                                  float                 for_width,
                                                  float                *min_out,
                                                  float                *nat_out)
{
  ShellLabelExpanderLayout *self = SHELL_LABEL_EXPANDER_LAYOUT (manager);
  ClutterActor *child = clutter_actor_get_first_child (container);
  float min = 0, nat = 0;

  if (child)
    {
      float nat2, exp_height;

      clutter_actor_get_preferred_height (child, -1, &min, &nat);
      clutter_actor_get_preferred_height (child, for_width, NULL, &nat2);
      exp_height = MIN (nat2, nat * self->expand_lines);
      min = min + self->expansion * (exp_height - min);
      nat = nat + self->expansion * (exp_height - nat);
    }

  if (min_out)
    *min_out = floorf (min);
  if (nat_out)
    *nat_out = floorf (nat);
}

static void
shell_label_expander_layout_set_property (GObject      *object,
                                          guint         prop_id,
                                          const GValue *value,
                                          GParamSpec   *pspec)
{
  ShellLabelExpanderLayout *self = SHELL_LABEL_EXPANDER_LAYOUT (object);
  double expansion;

  switch (prop_id)
    {
    case EXPANDER_PROP_EXPANSION:
      expansion = g_value_get_double (value);
      if (expansion != self->expansion)
        {
          self->expansion = expansion;
          g_object_notify_by_pspec (object, pspec);
          clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
        }
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_label_expander_layout_get_property (GObject    *object,
                                          guint       prop_id,
                                          GValue     *value,
                                          GParamSpec *pspec)
{
  switch (prop_id)
    {
    case EXPANDER_PROP_EXPANSION:
      g_value_set_double (value, SHELL_LABEL_EXPANDER_LAYOUT (object)->expansion);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_label_expander_layout_class_init (ShellLabelExpanderLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_label_expander_layout_set_property;
  object_class->get_property = shell_label_expander_layout_get_property;
  CLUTTER_LAYOUT_MANAGER_CLASS (klass)->get_preferred_height =
    shell_label_expander_layout_get_preferred_height;

  g_object_class_install_property (object_class, EXPANDER_PROP_EXPANSION,
    g_param_spec_double ("expansion", NULL, NULL, 0, 1, 0,
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
}

static void
shell_label_expander_layout_init (ShellLabelExpanderLayout *self)
{
  self->expand_lines = DEFAULT_EXPAND_LINES;
}

/* UrlHighlighter: a label whose links can be clicked */

#define SHELL_TYPE_URL_HIGHLIGHTER (shell_url_highlighter_get_type ())
G_DECLARE_FINAL_TYPE (ShellUrlHighlighter, shell_url_highlighter, SHELL, URL_HIGHLIGHTER, StLabel)

struct _ShellUrlHighlighter
{
  StLabel parent_instance;

  char *text;           /* markup */
  GArray *urls;         /* in the plain text, as character offsets */
  char link_color[8];
  gboolean cursor_changed;
  ClutterAction *click_gesture;
};

G_DEFINE_FINAL_TYPE (ShellUrlHighlighter, shell_url_highlighter, ST_TYPE_LABEL)

static void
url_highlighter_highlight (ShellUrlHighlighter *self)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  g_autoptr (GArray) urls = _shell_message_find_urls (self->text);
  GString *markup = g_string_new (NULL);
  int pos = 0;
  guint i;

  for (i = 0; i < urls->len; i++)
    {
      ShellUrlMatch *url = &g_array_index (urls, ShellUrlMatch, i);

      g_string_append_len (markup, self->text + pos, url->start - pos);
      g_string_append_printf (markup, "<span foreground=\"%s\"><u>", self->link_color);
      g_string_append_len (markup, self->text + url->start, url->end - url->start);
      g_string_append (markup, "</u></span>");
      pos = url->end;
    }
  g_string_append (markup, self->text + pos);

  clutter_text_set_markup (text, markup->str);
  g_string_free (markup, TRUE);
}

static void
url_highlighter_set_markup (ShellUrlHighlighter *self,
                            const char          *text,
                            gboolean             allow_markup)
{
  ClutterText *clutter_text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  g_autoptr (GArray) urls = NULL;
  const char *plain;
  guint i;

  g_free (self->text);
  self->text = text && *text ? shell_util_fix_markup (text, allow_markup) : g_strdup ("");

  clutter_text_set_markup (clutter_text, self->text);

  /* The plain text, without markup */
  plain = clutter_text_get_text (clutter_text);
  urls = _shell_message_find_urls (plain);

  g_array_set_size (self->urls, 0);
  for (i = 0; i < urls->len; i++)
    {
      ShellUrlMatch *url = &g_array_index (urls, ShellUrlMatch, i);
      ShellUrlMatch chars = {
        g_utf8_pointer_to_offset (plain, plain + url->start),
        g_utf8_pointer_to_offset (plain, plain + url->end),
      };

      g_array_append_val (self->urls, chars);
    }

  url_highlighter_highlight (self);
}

static int
url_highlighter_find_url_at_pos (ShellUrlHighlighter *self,
                                 float                x,
                                 float                y)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  int n_chars = g_utf8_strlen (clutter_text_get_text (text), -1);
  int find_pos = -1;
  guint i;
  int c;

  if (!clutter_actor_transform_stage_point (CLUTTER_ACTOR (self), x, y, &x, &y))
    return -1;

  for (c = 0; c < n_chars; c++)
    {
      float px, py, line_height;

      clutter_text_position_to_coords (text, c, &px, &py, &line_height);
      if (py > y || py + line_height < y || x < px)
        continue;
      find_pos = c;
    }

  if (find_pos == -1)
    return -1;

  for (i = 0; i < self->urls->len; i++)
    {
      ShellUrlMatch *url = &g_array_index (self->urls, ShellUrlMatch, i);

      if (find_pos >= url->start && find_pos < url->end)
        return i;
    }

  return -1;
}

static int
url_highlighter_url_at_gesture (ShellUrlHighlighter *self)
{
  graphene_point_t point;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (self->click_gesture), &point);
  return url_highlighter_find_url_at_pos (self, point.x, point.y);
}

static gboolean
on_url_may_recognize (ClutterGesture      *gesture,
                      ShellUrlHighlighter *self)
{
  return url_highlighter_url_at_gesture (self) != -1;
}

static void
on_url_clicked (ClutterGesture      *gesture,
                ShellUrlHighlighter *self)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  int url_id = url_highlighter_url_at_gesture (self);
  g_autoptr (GAppLaunchContext) context = NULL;
  g_autofree char *url = NULL;
  ShellUrlMatch *match;

  if (url_id == -1)
    return;

  match = &g_array_index (self->urls, ShellUrlMatch, url_id);
  url = g_utf8_substring (clutter_text_get_text (text), match->start, match->end);
  if (!strchr (url, ':'))
    {
      char *with_scheme = g_strconcat ("http://", url, NULL);

      g_free (url);
      url = with_scheme;
    }

  context = G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
  g_app_info_launch_default_for_uri (url, context, NULL);
}

static void
on_url_motion (ClutterAction       *controller,
               ClutterSprite       *sprite,
               float                x,
               float                y,
               ShellUrlHighlighter *self)
{
  int url_id;

  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self)) ||
      clutter_actor_get_paint_opacity (CLUTTER_ACTOR (self)) == 0)
    return;

  url_id = url_highlighter_find_url_at_pos (self, x, y);
  if (url_id != -1 && !self->cursor_changed)
    {
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_POINTER);
      self->cursor_changed = TRUE;
    }
  else if (url_id == -1)
    {
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_DEFAULT);
      self->cursor_changed = FALSE;
    }
}

static void
on_url_leave (ClutterAction       *controller,
              ClutterSprite       *sprite,
              ShellUrlHighlighter *self)
{
  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self)) ||
      clutter_actor_get_paint_opacity (CLUTTER_ACTOR (self)) == 0)
    return;

  if (self->cursor_changed)
    {
      self->cursor_changed = FALSE;
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_DEFAULT);
    }
}

static void
shell_url_highlighter_style_changed (StWidget *widget)
{
  ShellUrlHighlighter *self = SHELL_URL_HIGHLIGHTER (widget);
  StThemeNode *node;
  CoglColor color;

  ST_WIDGET_CLASS (shell_url_highlighter_parent_class)->style_changed (widget);

  node = st_widget_get_theme_node (widget);
  if (st_theme_node_lookup_color (node, "link-color", FALSE, &color))
    {
      g_autofree char *color_string = cogl_color_to_string (&color);

      if (strncmp (color_string, self->link_color, 7) != 0)
        {
          g_strlcpy (self->link_color, color_string, sizeof (self->link_color));
          url_highlighter_highlight (self);
        }
    }
}

static void
shell_url_highlighter_finalize (GObject *object)
{
  ShellUrlHighlighter *self = SHELL_URL_HIGHLIGHTER (object);

  g_free (self->text);
  g_array_unref (self->urls);

  G_OBJECT_CLASS (shell_url_highlighter_parent_class)->finalize (object);
}

static void
shell_url_highlighter_class_init (ShellUrlHighlighterClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_url_highlighter_finalize;
  ST_WIDGET_CLASS (klass)->style_changed = shell_url_highlighter_style_changed;
}

static void
shell_url_highlighter_init (ShellUrlHighlighter *self)
{
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self)));
  ClutterAction *motion;

  self->text = g_strdup ("");
  self->urls = g_array_new (FALSE, FALSE, sizeof (ShellUrlMatch));
  g_strlcpy (self->link_color, "#ccccff", sizeof (self->link_color));

  clutter_actor_set_reactive (CLUTTER_ACTOR (self), TRUE);
  st_widget_add_style_class_name (ST_WIDGET (self), "url-highlighter");
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_set_x_align (CLUTTER_ACTOR (self), CLUTTER_ACTOR_ALIGN_START);

  clutter_text_set_line_wrap (text, TRUE);
  clutter_text_set_line_wrap_mode (text, PANGO_WRAP_WORD_CHAR);

  self->click_gesture = clutter_click_gesture_new ();
  g_signal_connect (self->click_gesture, "recognize", G_CALLBACK (on_url_clicked), self);
  g_signal_connect (self->click_gesture, "may-recognize", G_CALLBACK (on_url_may_recognize), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), self->click_gesture);

  motion = clutter_motion_controller_new ();
  g_signal_connect (motion, "leave", G_CALLBACK (on_url_leave), self);
  g_signal_connect (motion, "motion", G_CALLBACK (on_url_motion), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), motion);
}

/* ShellMessage */

typedef struct
{
  ShellMessageSource *source;

  StIcon *source_icon;
  ClutterEffect *source_icon_effect;
  StLabel *source_title;
  StLabel *time_label;
  StButton *expand_button;
  StButton *close_button;

  StBin *action_bin;
  StIcon *icon;
  StBoxLayout *media_controls;
  StLabel *title_label;
  ShellUrlHighlighter *body_label;
  StBin *body_bin;

  char *title;
  char *body;
  gboolean use_body_markup;
  GDateTime *datetime;
  gboolean expanded;
} ShellMessagePrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellMessage, shell_message, ST_TYPE_BUTTON)

enum
{
  MSG_PROP_0,
  MSG_PROP_SOURCE,
  MSG_PROP_TITLE,
  MSG_PROP_BODY,
  MSG_PROP_USE_BODY_MARKUP,
  MSG_PROP_ICON,
  MSG_PROP_DATETIME,
  MSG_PROP_EXPANDED,
  MSG_N_PROPS
};

static GParamSpec *msg_props[MSG_N_PROPS];

enum
{
  MSG_CLOSE,
  MSG_EXPANDED,
  MSG_UNEXPANDED,
  MSG_N_SIGNALS
};

static guint msg_signals[MSG_N_SIGNALS];

static void
message_update_time_label (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  if (priv->datetime)
    {
      g_autofree char *text = format_time_span (priv->datetime);

      st_label_set_text (priv->time_label, text);
    }
}

static void
on_time_label_mapped (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  if (clutter_actor_is_mapped (CLUTTER_ACTOR (priv->time_label)))
    message_update_time_label (self);
}

static void
message_update_expand_button (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  ClutterText *text;
  gboolean can_expand;

  if (!clutter_actor_has_allocation (CLUTTER_ACTOR (priv->body_label)))
    return;

  text = CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (priv->body_label)));
  can_expand = pango_layout_is_ellipsized (clutter_text_get_layout (text)) ||
               priv->expanded ||
               st_bin_get_child (priv->action_bin) != NULL;

  /* Opacity, not visibility, to avoid a relayout */
  clutter_actor_set_opacity (CLUTTER_ACTOR (priv->expand_button), can_expand ? 255 : 0);
}

static void
on_icon_symbolic (StIcon *icon)
{
  if (st_icon_get_is_symbolic (icon))
    st_widget_add_style_class_name (ST_WIDGET (icon), "message-themed-icon");
  else
    st_widget_remove_style_class_name (ST_WIDGET (icon), "message-themed-icon");
}

static void
on_source_icon_style_changed (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (priv->source_icon));

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->source_icon_effect),
                                  st_theme_node_get_icon_style (node) == ST_ICON_STYLE_SYMBOLIC);
}

static gboolean
source_title_transform (GBinding     *binding,
                        const GValue *from,
                        GValue       *to,
                        gpointer      user_data)
{
  const char *title = g_value_get_string (from);

  /* Translators: this is the string displayed in the header when a message
   * source doesn't have a name */
  g_value_set_string (to, title && *title ? title : _("Unknown App"));
  return TRUE;
}

static void
on_expand_clicked (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  if (priv->expanded)
    shell_message_unexpand (self, TRUE);
  else
    shell_message_expand (self, TRUE);
}

static void
message_set_source (ShellMessage       *self,
                    ShellMessageSource *source)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  if (!source)
    return;

  priv->source = g_object_ref (source);
  g_object_bind_property_full (source, "title", priv->source_title, "text",
                               G_BINDING_SYNC_CREATE, source_title_transform, NULL, NULL, NULL);
  g_object_bind_property (source, "icon", priv->source_icon, "gicon", G_BINDING_SYNC_CREATE);
}

static gboolean
shell_message_real_can_close (ShellMessage *self)
{
  return FALSE;
}

static gboolean
on_close_binding (GObject             *object,
                  const char          *action,
                  guint                keyval,
                  ClutterModifierType  mods,
                  gpointer             data)
{
  ShellMessage *self = SHELL_MESSAGE (object);

  if (shell_message_can_close (self))
    shell_message_close (self);
  return CLUTTER_EVENT_STOP;
}

static void
shell_message_constructed (GObject *object)
{
  ShellMessage *self = SHELL_MESSAGE (object);
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  G_OBJECT_CLASS (shell_message_parent_class)->constructed (object);

  shell_actor_set_visible (CLUTTER_ACTOR (priv->close_button), shell_message_can_close (self));
}

static void
shell_message_dispose (GObject *object)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (SHELL_MESSAGE (object));

  g_clear_object (&priv->source);

  G_OBJECT_CLASS (shell_message_parent_class)->dispose (object);
}

static void
shell_message_finalize (GObject *object)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (SHELL_MESSAGE (object));

  g_free (priv->title);
  g_free (priv->body);
  g_clear_pointer (&priv->datetime, g_date_time_unref);

  G_OBJECT_CLASS (shell_message_parent_class)->finalize (object);
}

static void
message_set_datetime (ShellMessage *self,
                      GDateTime    *datetime)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  if (priv->datetime == datetime ||
      (priv->datetime && datetime && g_date_time_equal (priv->datetime, datetime)))
    return;

  g_clear_pointer (&priv->datetime, g_date_time_unref);
  priv->datetime = datetime ? g_date_time_ref (datetime) : NULL;

  shell_actor_set_visible (CLUTTER_ACTOR (priv->time_label), datetime != NULL);
  if (clutter_actor_is_mapped (CLUTTER_ACTOR (priv->time_label)))
    message_update_time_label (self);

  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_DATETIME]);
}

static void
message_set_use_body_markup (ShellMessage *self,
                             gboolean      enable)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  g_autofree char *body = NULL;

  enable = !!enable;
  if (priv->use_body_markup == enable)
    return;

  priv->use_body_markup = enable;
  body = g_strdup (priv->body);
  shell_message_set_body (self, body);
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_USE_BODY_MARKUP]);
}

static void
shell_message_set_property (GObject      *object,
                            guint         prop_id,
                            const GValue *value,
                            GParamSpec   *pspec)
{
  ShellMessage *self = SHELL_MESSAGE (object);

  switch (prop_id)
    {
    case MSG_PROP_SOURCE:
      message_set_source (self, g_value_get_object (value));
      break;
    case MSG_PROP_TITLE:
      shell_message_set_title (self, g_value_get_string (value));
      break;
    case MSG_PROP_BODY:
      shell_message_set_body (self, g_value_get_string (value));
      break;
    case MSG_PROP_USE_BODY_MARKUP:
      message_set_use_body_markup (self, g_value_get_boolean (value));
      break;
    case MSG_PROP_ICON:
      shell_message_set_icon (self, g_value_get_object (value));
      break;
    case MSG_PROP_DATETIME:
      message_set_datetime (self, g_value_get_boxed (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_get_property (GObject    *object,
                            guint       prop_id,
                            GValue     *value,
                            GParamSpec *pspec)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (SHELL_MESSAGE (object));

  switch (prop_id)
    {
    case MSG_PROP_SOURCE:
      g_value_set_object (value, priv->source);
      break;
    case MSG_PROP_TITLE:
      g_value_set_string (value, priv->title);
      break;
    case MSG_PROP_BODY:
      g_value_set_string (value, priv->body);
      break;
    case MSG_PROP_USE_BODY_MARKUP:
      g_value_set_boolean (value, priv->use_body_markup);
      break;
    case MSG_PROP_ICON:
      g_value_set_object (value, st_icon_get_gicon (priv->icon));
      break;
    case MSG_PROP_DATETIME:
      g_value_set_boxed (value, priv->datetime);
      break;
    case MSG_PROP_EXPANDED:
      g_value_set_boolean (value, priv->expanded);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_class_init (ShellMessageClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterBindingPool *pool;
  GParamFlags rw = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;

  object_class->constructed = shell_message_constructed;
  object_class->dispose = shell_message_dispose;
  object_class->finalize = shell_message_finalize;
  object_class->set_property = shell_message_set_property;
  object_class->get_property = shell_message_get_property;

  klass->can_close = shell_message_real_can_close;

  msg_props[MSG_PROP_SOURCE] =
    g_param_spec_object ("source", NULL, NULL, SHELL_TYPE_MESSAGE_SOURCE,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  msg_props[MSG_PROP_TITLE] = g_param_spec_string ("title", NULL, NULL, NULL, rw);
  msg_props[MSG_PROP_BODY] = g_param_spec_string ("body", NULL, NULL, NULL, rw);
  msg_props[MSG_PROP_USE_BODY_MARKUP] =
    g_param_spec_boolean ("use-body-markup", NULL, NULL, FALSE, rw);
  msg_props[MSG_PROP_ICON] = g_param_spec_object ("icon", NULL, NULL, G_TYPE_ICON, rw);
  msg_props[MSG_PROP_DATETIME] =
    g_param_spec_boxed ("datetime", NULL, NULL, G_TYPE_DATE_TIME, rw);
  msg_props[MSG_PROP_EXPANDED] =
    g_param_spec_boolean ("expanded", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, MSG_N_PROPS, msg_props);

  /**
   * ShellMessage::close:
   * @self: the message
   *
   * The user asked to close the message.
   */
  msg_signals[MSG_CLOSE] =
    g_signal_new ("close", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  G_STRUCT_OFFSET (ShellMessageClass, close),
                  NULL, NULL, NULL, G_TYPE_NONE, 0);
  msg_signals[MSG_EXPANDED] =
    g_signal_new ("expanded", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  msg_signals[MSG_UNEXPANDED] =
    g_signal_new ("unexpanded", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "close", CLUTTER_KEY_BackSpace, 0,
                                       G_CALLBACK (on_close_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "close", CLUTTER_KEY_Delete, 0,
                                       G_CALLBACK (on_close_binding), NULL, NULL);
}

static void
shell_message_init (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  ClutterActor *vbox, *header, *header_content, *hbox, *content_box;
  graphene_point_t center = GRAPHENE_POINT_INIT (0.5, 0.5);

  st_widget_set_style_class_name (ST_WIDGET (self), "message");
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_NOTIFICATION);
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_set_y_expand (CLUTTER_ACTOR (self), FALSE);

  vbox = g_object_new (ST_TYPE_BOX_LAYOUT,
                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                       "x-expand", TRUE,
                       NULL);
  st_bin_set_child (ST_BIN (self), vbox);

  /* Header */
  header = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "message-header", "x-expand", TRUE, NULL);
  clutter_actor_add_child (vbox, header);

  priv->source_icon_effect = clutter_desaturate_effect_new (1.0);
  priv->source_icon = g_object_new (ST_TYPE_ICON,
                                    "style-class", "message-source-icon",
                                    "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    "fallback-icon-name", "application-x-executable-symbolic",
                                    NULL);
  clutter_actor_add_effect (CLUTTER_ACTOR (priv->source_icon), priv->source_icon_effect);
  clutter_actor_add_child (header, CLUTTER_ACTOR (priv->source_icon));
  g_signal_connect_swapped (priv->source_icon, "style-changed",
                            G_CALLBACK (on_source_icon_style_changed), self);

  header_content = g_object_new (ST_TYPE_BOX_LAYOUT,
                                 "style-class", "message-header-content",
                                 "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "x-expand", TRUE,
                                 NULL);
  clutter_actor_add_child (header, header_content);

  priv->expand_button = g_object_new (ST_TYPE_BUTTON,
                                      "style-class", "message-expand-button",
                                      "icon-name", "notification-expand-symbolic",
                                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                      "pivot-point", &center,
                                      NULL);
  clutter_actor_add_child (header, CLUTTER_ACTOR (priv->expand_button));

  priv->close_button = g_object_new (ST_TYPE_BUTTON,
                                     "style-class", "message-close-button",
                                     "icon-name", "window-close-symbolic",
                                     "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                     NULL);
  clutter_actor_add_child (header, CLUTTER_ACTOR (priv->close_button));

  priv->source_title = g_object_new (ST_TYPE_LABEL,
                                     "style-class", "message-source-title",
                                     "y-align", CLUTTER_ACTOR_ALIGN_END,
                                     NULL);
  clutter_actor_add_child (header_content, CLUTTER_ACTOR (priv->source_title));

  priv->time_label = g_object_new (ST_TYPE_LABEL,
                                   "style-class", "event-time",
                                   "x-expand", TRUE,
                                   "y-expand", TRUE,
                                   "x-align", CLUTTER_ACTOR_ALIGN_START,
                                   "y-align", CLUTTER_ACTOR_ALIGN_END,
                                   "visible", FALSE,
                                   NULL);
  clutter_actor_add_child (header_content, CLUTTER_ACTOR (priv->time_label));
  g_signal_connect_swapped (priv->time_label, "notify::mapped",
                            G_CALLBACK (on_time_label_mapped), self);

  /* Contents */
  hbox = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "message-box", NULL);
  clutter_actor_add_child (vbox, hbox);

  priv->action_bin = g_object_new (ST_TYPE_BIN,
                                   "style-class", "message-action-bin",
                                   "layout-manager", shell_scale_layout_new (),
                                   "visible", FALSE,
                                   NULL);
  clutter_actor_add_child (vbox, CLUTTER_ACTOR (priv->action_bin));

  priv->icon = g_object_new (ST_TYPE_ICON,
                             "style-class", "message-icon",
                             "y-expand", TRUE,
                             "y-align", CLUTTER_ACTOR_ALIGN_START,
                             "visible", FALSE,
                             NULL);
  clutter_actor_add_child (hbox, CLUTTER_ACTOR (priv->icon));
  g_signal_connect (priv->icon, "notify::is-symbolic", G_CALLBACK (on_icon_symbolic), NULL);

  content_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                              "style-class", "message-content",
                              "orientation", CLUTTER_ORIENTATION_VERTICAL,
                              "x-expand", TRUE,
                              NULL);
  clutter_actor_add_child (hbox, content_box);

  priv->media_controls = g_object_new (ST_TYPE_BOX_LAYOUT, NULL);
  clutter_actor_add_child (hbox, CLUTTER_ACTOR (priv->media_controls));

  priv->title_label = g_object_new (ST_TYPE_LABEL,
                                    "style-class", "message-title",
                                    "y-align", CLUTTER_ACTOR_ALIGN_END,
                                    NULL);
  clutter_actor_add_child (content_box, CLUTTER_ACTOR (priv->title_label));

  priv->body_label = g_object_new (SHELL_TYPE_URL_HIGHLIGHTER, NULL);
  st_widget_add_style_class_name (ST_WIDGET (priv->body_label), "message-body");
  priv->body_bin = g_object_new (ST_TYPE_BIN,
                                 "x-expand", TRUE,
                                 "layout-manager", g_object_new (SHELL_TYPE_LABEL_EXPANDER_LAYOUT, NULL),
                                 "child", priv->body_label,
                                 NULL);
  clutter_actor_add_child (content_box, CLUTTER_ACTOR (priv->body_bin));

  g_signal_connect_swapped (priv->close_button, "clicked", G_CALLBACK (shell_message_close), self);
  g_signal_connect_swapped (priv->expand_button, "clicked", G_CALLBACK (on_expand_clicked), self);
  g_signal_connect_swapped (priv->body_label, "notify::allocation",
                            G_CALLBACK (message_update_expand_button), self);
  message_update_expand_button (self);
}

/**
 * shell_message_close:
 * @self: a #ShellMessage
 *
 * Emits #ShellMessage::close.
 */
void
shell_message_close (ShellMessage *self)
{
  g_signal_emit (self, msg_signals[MSG_CLOSE], 0);
}

gboolean
shell_message_can_close (ShellMessage *self)
{
  return SHELL_MESSAGE_GET_CLASS (self)->can_close (self);
}

gboolean
shell_message_get_expanded (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  return priv->expanded;
}

/**
 * shell_message_get_expand_button:
 * @self: a #ShellMessage
 *
 * Returns: (transfer none): the header's expand button
 */
StButton *
shell_message_get_expand_button (ShellMessage *self)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  return priv->expand_button;
}

/**
 * shell_message_set_title:
 * @self: a #ShellMessage
 * @title: (nullable): the title
 */
void
shell_message_set_title (ShellMessage *self,
                         const char   *title)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  g_autofree char *markup = NULL;

  g_free (priv->title);
  priv->title = title && *title ? limit_string (title, MAX_TITLE_LENGTH) : NULL;

  if (priv->title)
    {
      g_autofree char *line = newlines_to_spaces (priv->title);

      markup = shell_util_fix_markup (line, FALSE);
    }

  clutter_text_set_markup (CLUTTER_TEXT (st_label_get_clutter_text (priv->title_label)),
                           markup ? markup : "");
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_TITLE]);
}

/**
 * shell_message_set_body:
 * @self: a #ShellMessage
 * @body: (nullable): the body
 */
void
shell_message_set_body (ShellMessage *self,
                        const char   *body)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  g_autofree char *line = NULL;
  char *limited = body && *body ? limit_string (body, MAX_BODY_LENGTH) : NULL;

  g_free (priv->body);
  priv->body = limited;

  line = priv->body ? newlines_to_spaces (priv->body) : g_strdup ("");
  url_highlighter_set_markup (priv->body_label, line, priv->use_body_markup);
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_BODY]);
}

/**
 * shell_message_set_icon:
 * @self: a #ShellMessage
 * @icon: (nullable): the icon
 */
void
shell_message_set_icon (ShellMessage *self,
                        GIcon        *icon)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  st_icon_set_gicon (priv->icon, icon);
  shell_actor_set_visible (CLUTTER_ACTOR (priv->icon), icon != NULL);
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_ICON]);
}

/**
 * shell_message_set_action_area:
 * @self: a #ShellMessage
 * @actor: (nullable): actions shown while expanded
 */
void
shell_message_set_action_area (ShellMessage *self,
                               ClutterActor *actor)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  st_bin_set_child (priv->action_bin, actor);
  shell_actor_set_visible (CLUTTER_ACTOR (priv->action_bin), actor && priv->expanded);
  message_update_expand_button (self);
}

static StButton *
message_add_media_control (ShellMessage *self,
                           const char   *icon_name,
                           GCallback     callback)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  StButton *button = g_object_new (ST_TYPE_BUTTON,
                                   "style-class", "message-media-control",
                                   "icon-name", icon_name,
                                   NULL);

  g_signal_connect_swapped (button, "clicked", callback, self);
  clutter_actor_add_child (CLUTTER_ACTOR (priv->media_controls), CLUTTER_ACTOR (button));
  return button;
}

static void
ease_expansion (ShellMessage *self,
                double        to,
                guint         duration)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  GValue value = G_VALUE_INIT;

  g_value_init (&value, G_TYPE_DOUBLE);
  g_value_set_double (&value, to);
  shell_ease_property (CLUTTER_ACTOR (priv->body_bin), "@layout.expansion", &value,
                       duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  g_value_unset (&value);
}

/**
 * shell_message_expand:
 * @self: a #ShellMessage
 * @animate: whether to animate
 *
 * Shows more of the body, and the action area.
 */
void
shell_message_expand (ShellMessage *self,
                      gboolean      animate)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  guint duration = animate ? ANIMATION_TIME : 0;

  if (priv->expanded)
    return;

  priv->expanded = TRUE;
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_EXPANDED]);

  shell_actor_set_visible (CLUTTER_ACTOR (priv->action_bin),
                             st_bin_get_child (priv->action_bin) != NULL);

  ease_expansion (self, 1, duration);

  clutter_actor_set_scale (CLUTTER_ACTOR (priv->action_bin), 1, 0);
  shell_ease_float (CLUTTER_ACTOR (priv->action_bin), "scale-y", 1, duration,
                    CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  shell_ease_float (CLUTTER_ACTOR (priv->expand_button), "rotation-angle-z", 180, duration,
                    CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  g_signal_emit (self, msg_signals[MSG_EXPANDED], 0);
}

static void
on_unexpanded (ClutterActor *actor,
               gboolean      finished,
               gpointer      user_data)
{
  ShellMessage *self = user_data;
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);

  clutter_actor_hide (CLUTTER_ACTOR (priv->action_bin));
  priv->expanded = FALSE;
  g_object_notify_by_pspec (G_OBJECT (self), msg_props[MSG_PROP_EXPANDED]);
}

/**
 * shell_message_unexpand:
 * @self: a #ShellMessage
 * @animate: whether to animate
 *
 * Goes back to the short form.
 */
void
shell_message_unexpand (ShellMessage *self,
                        gboolean      animate)
{
  ShellMessagePrivate *priv = shell_message_get_instance_private (self);
  guint duration = animate ? ANIMATION_TIME : 0;

  ease_expansion (self, 0, duration);

  shell_ease_float (CLUTTER_ACTOR (priv->action_bin), "scale-y", 0, duration,
                    CLUTTER_EASE_OUT_QUAD, on_unexpanded, self);

  shell_ease_float (CLUTTER_ACTOR (priv->expand_button), "rotation-angle-z", 0, duration,
                    CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  g_signal_emit (self, msg_signals[MSG_UNEXPANDED], 0);
}

/* ShellNotificationMessage */

struct _ShellNotificationMessage
{
  ShellMessage parent_instance;

  ShellNotification *notification;
  gboolean closed;
  StBoxLayout *button_box;
  GHashTable *action_buttons; /* ShellNotificationAction → StButton */
};

G_DEFINE_FINAL_TYPE (ShellNotificationMessage, shell_notification_message, SHELL_TYPE_MESSAGE)

enum
{
  NM_PROP_0,
  NM_PROP_NOTIFICATION,
};

static void
on_action_button_clicked (StButton                *button,
                          int                      clicked_button,
                          ShellNotificationAction *action)
{
  shell_notification_action_activate (action);
}

static void
notification_message_add_action (ShellNotificationMessage *self,
                                 ShellNotificationAction  *action)
{
  StButton *button;

  if (!self->button_box)
    {
      self->button_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                       "x-expand", TRUE,
                                       "style-class", "notification-buttons-bin",
                                       NULL);
      shell_message_set_action_area (SHELL_MESSAGE (self), CLUTTER_ACTOR (self->button_box));
      st_focus_manager_add_group (st_focus_manager_get_for_stage (CLUTTER_STAGE (shell_global_get_stage (shell_global_get ()))),
                                  ST_WIDGET (self->button_box));
    }

  if (clutter_actor_get_n_children (CLUTTER_ACTOR (self->button_box)) >= MAX_NOTIFICATION_BUTTONS)
    return;

  button = g_object_new (ST_TYPE_BUTTON,
                         "style-class", "notification-button",
                         "x-expand", TRUE,
                         "label", shell_notification_action_get_label (action),
                         NULL);
  g_signal_connect_object (button, "clicked", G_CALLBACK (on_action_button_clicked), action, 0);

  g_hash_table_insert (self->action_buttons, g_object_ref (action), button);
  clutter_actor_add_child (CLUTTER_ACTOR (self->button_box), CLUTTER_ACTOR (button));
}

static void
on_action_added (ShellNotification        *notification,
                 ShellNotificationAction  *action,
                 ShellNotificationMessage *self)
{
  notification_message_add_action (self, action);
}

static void
on_action_removed (ShellNotification        *notification,
                   ShellNotificationAction  *action,
                   ShellNotificationMessage *self)
{
  ClutterActor *button = g_hash_table_lookup (self->action_buttons, action);

  if (button)
    {
      g_hash_table_remove (self->action_buttons, action);
      clutter_actor_destroy (button);
    }
}

static void
on_notification_destroy (ShellNotification        *notification,
                         guint                     reason,
                         ShellNotificationMessage *self)
{
  g_signal_handlers_disconnect_by_data (notification, self);
  g_clear_object (&self->notification);

  if (!self->closed)
    shell_message_close (SHELL_MESSAGE (self));
}

static void
shell_notification_message_close (ShellMessage *message)
{
  ShellNotificationMessage *self = SHELL_NOTIFICATION_MESSAGE (message);

  self->closed = TRUE;
  if (self->notification)
    shell_notification_destroy (self->notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static gboolean
shell_notification_message_can_close (ShellMessage *message)
{
  return TRUE;
}

static void
shell_notification_message_clicked (StButton *button,
                                    int       clicked_button)
{
  ShellNotificationMessage *self = SHELL_NOTIFICATION_MESSAGE (button);

  if (self->notification)
    shell_notification_activate (self->notification);
}

static void
shell_notification_message_set_property (GObject      *object,
                                         guint         prop_id,
                                         const GValue *value,
                                         GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case NM_PROP_NOTIFICATION:
      SHELL_NOTIFICATION_MESSAGE (object)->notification = g_value_dup_object (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_message_get_property (GObject    *object,
                                         guint       prop_id,
                                         GValue     *value,
                                         GParamSpec *pspec)
{
  switch (prop_id)
    {
    case NM_PROP_NOTIFICATION:
      g_value_set_object (value, SHELL_NOTIFICATION_MESSAGE (object)->notification);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_message_constructed (GObject *object)
{
  ShellNotificationMessage *self = SHELL_NOTIFICATION_MESSAGE (object);
  ShellNotification *notification = self->notification;
  GList *actions, *l;

  G_OBJECT_CLASS (shell_notification_message_parent_class)->constructed (object);

  if (!notification)
    return;

  g_signal_connect (notification, "action-added", G_CALLBACK (on_action_added), self);
  g_signal_connect (notification, "action-removed", G_CALLBACK (on_action_removed), self);
  g_signal_connect (notification, "destroy", G_CALLBACK (on_notification_destroy), self);

  g_object_bind_property (notification, "title", self, "title", G_BINDING_SYNC_CREATE);
  g_object_bind_property (notification, "body", self, "body", G_BINDING_SYNC_CREATE);
  g_object_bind_property (notification, "use-body-markup", self, "use-body-markup",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (notification, "datetime", self, "datetime", G_BINDING_SYNC_CREATE);
  g_object_bind_property (notification, "gicon", self, "icon", G_BINDING_SYNC_CREATE);

  actions = shell_notification_get_actions (notification);
  for (l = actions; l; l = l->next)
    notification_message_add_action (self, l->data);
  g_list_free (actions);
}

static void
shell_notification_message_dispose (GObject *object)
{
  ShellNotificationMessage *self = SHELL_NOTIFICATION_MESSAGE (object);

  if (self->notification)
    g_signal_handlers_disconnect_by_data (self->notification, self);
  g_clear_object (&self->notification);
  g_clear_pointer (&self->action_buttons, g_hash_table_unref);

  G_OBJECT_CLASS (shell_notification_message_parent_class)->dispose (object);
}

static void
shell_notification_message_class_init (ShellNotificationMessageClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellMessageClass *message_class = SHELL_MESSAGE_CLASS (klass);

  object_class->constructed = shell_notification_message_constructed;
  object_class->dispose = shell_notification_message_dispose;
  object_class->set_property = shell_notification_message_set_property;
  object_class->get_property = shell_notification_message_get_property;

  ST_BUTTON_CLASS (klass)->clicked = shell_notification_message_clicked;
  message_class->close = shell_notification_message_close;
  message_class->can_close = shell_notification_message_can_close;

  g_object_class_install_property (object_class, NM_PROP_NOTIFICATION,
    g_param_spec_object ("notification", NULL, NULL, SHELL_TYPE_NOTIFICATION,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS));
}

static void
shell_notification_message_init (ShellNotificationMessage *self)
{
  self->action_buttons = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
}

/**
 * shell_notification_message_new:
 * @notification: a notification
 *
 * Returns: (transfer floating): a message showing @notification
 */
ShellNotificationMessage *
shell_notification_message_new (ShellNotification *notification)
{
  return g_object_new (SHELL_TYPE_NOTIFICATION_MESSAGE,
                       "source", shell_notification_get_source (notification),
                       "notification", notification,
                       NULL);
}

/**
 * shell_notification_message_get_notification:
 * @self: a #ShellNotificationMessage
 *
 * Returns: (transfer none) (nullable): the notification, until it is
 *   destroyed
 */
ShellNotification *
shell_notification_message_get_notification (ShellNotificationMessage *self)
{
  return self->notification;
}

/* ShellMediaMessage */

struct _ShellMediaMessage
{
  ShellMessage parent_instance;

  ShellMprisPlayer *player;
  ShellNotificationPolicy *policy;
  char *policy_id;
  StButton *prev_button;
  StButton *play_pause_button;
  StButton *next_button;
};

G_DEFINE_FINAL_TYPE (ShellMediaMessage, shell_media_message, SHELL_TYPE_MESSAGE)

static void
media_message_apply_policy (ShellMediaMessage *self)
{
  ShellSessionMode *mode = shell_session_mode_get_default ();

  shell_actor_set_visible (CLUTTER_ACTOR (self),
                             self->policy &&
                             shell_notification_policy_get_enable (self->policy) &&
                             (!shell_session_mode_get_is_locked (mode) ||
                              shell_notification_policy_get_show_in_lock_screen (self->policy)));
}

static void
media_message_update (ShellMediaMessage *self)
{
  ShellMessage *message = SHELL_MESSAGE (self);
  const char *cover_url = shell_mpris_player_get_track_cover_url (self->player);
  const char *status = shell_mpris_player_get_status (self->player);
  ShellApp *app = shell_mpris_player_get_app (self->player);
  g_autofree char *artists = g_strjoinv (", ", (GStrv) shell_mpris_player_get_track_artists (self->player));
  g_autofree char *app_id = NULL;
  g_autoptr (GIcon) icon = NULL;
  gboolean is_playing = g_strcmp0 (status, "Playing") == 0;

  if (cover_url && *cover_url)
    {
      g_autoptr (GFile) file = g_file_new_for_uri (cover_url);

      icon = g_file_icon_new (file);
    }
  else
    {
      icon = g_themed_icon_new ("audio-x-generic-symbolic");
    }

  shell_message_set_title (message, shell_mpris_player_get_track_title (self->player));
  shell_message_set_body (message, artists);
  shell_message_set_icon (message, icon);

  st_button_set_icon_name (self->play_pause_button,
                           is_playing ? "media-playback-pause-symbolic"
                                      : "media-playback-start-symbolic");

  clutter_actor_set_reactive (CLUTTER_ACTOR (self->prev_button),
                              shell_mpris_player_get_can_go_previous (self->player));
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->next_button),
                              shell_mpris_player_get_can_go_next (self->player));

  if (app)
    {
      const char *id = shell_app_get_id (app);

      app_id = g_str_has_suffix (id, ".desktop")
        ? g_strndup (id, strlen (id) - strlen (".desktop"))
        : g_strdup (id);
    }
  else
    {
      app_id = g_strdup ("generic");
    }

  if (g_strcmp0 (self->policy_id, app_id) != 0)
    {
      if (self->policy)
        {
          g_signal_handlers_disconnect_by_data (self->policy, self);
          shell_notification_policy_destroy (self->policy);
        }
      g_clear_object (&self->policy);

      self->policy = shell_notification_policy_new_for_app (app);
      g_free (self->policy_id);
      self->policy_id = g_steal_pointer (&app_id);

      /* Lists the player in the notification settings */
      shell_notification_policy_store (self->policy);

      g_signal_connect_swapped (self->policy, "notify::enable",
                                G_CALLBACK (media_message_apply_policy), self);
      g_signal_connect_swapped (self->policy, "notify::show-in-lock-screen",
                                G_CALLBACK (media_message_apply_policy), self);
      media_message_apply_policy (self);
    }
}

static void
on_previous (ShellMediaMessage *self)
{
  shell_mpris_player_previous (self->player);
}

static void
on_play_pause (ShellMediaMessage *self)
{
  shell_mpris_player_play_pause (self->player);
}

static void
on_next (ShellMediaMessage *self)
{
  shell_mpris_player_next (self->player);
}

static void
shell_media_message_clicked (StButton *button,
                             int       clicked_button)
{
  ShellMediaMessage *self = SHELL_MEDIA_MESSAGE (button);

  if (shell_session_mode_get_is_locked (shell_session_mode_get_default ()))
    return;

  shell_mpris_player_raise (self->player);
  g_signal_emit_by_name (shell_global_get (), "launching-from-menu");
}

static void
shell_media_message_dispose (GObject *object)
{
  ShellMediaMessage *self = SHELL_MEDIA_MESSAGE (object);

  if (self->player)
    g_signal_handlers_disconnect_by_data (self->player, self);
  g_clear_object (&self->player);

  if (self->policy)
    g_signal_handlers_disconnect_by_data (self->policy, self);
  g_clear_object (&self->policy);

  G_OBJECT_CLASS (shell_media_message_parent_class)->dispose (object);
}

static void
shell_media_message_finalize (GObject *object)
{
  g_free (SHELL_MEDIA_MESSAGE (object)->policy_id);

  G_OBJECT_CLASS (shell_media_message_parent_class)->finalize (object);
}

static void
shell_media_message_class_init (ShellMediaMessageClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_media_message_dispose;
  object_class->finalize = shell_media_message_finalize;
  ST_BUTTON_CLASS (klass)->clicked = shell_media_message_clicked;
}

static void
shell_media_message_init (ShellMediaMessage *self)
{
  st_widget_add_style_class_name (ST_WIDGET (self), "media-message");

  self->prev_button = message_add_media_control (SHELL_MESSAGE (self), "media-skip-backward-symbolic",
                                                 G_CALLBACK (on_previous));
  self->play_pause_button = message_add_media_control (SHELL_MESSAGE (self), "",
                                                       G_CALLBACK (on_play_pause));
  self->next_button = message_add_media_control (SHELL_MESSAGE (self), "media-skip-forward-symbolic",
                                                 G_CALLBACK (on_next));
}

/**
 * shell_media_message_new:
 * @player: a media player
 *
 * Returns: (transfer floating): a message with controls for @player
 */
ShellMediaMessage *
shell_media_message_new (ShellMprisPlayer *player)
{
  ShellMediaMessage *self = g_object_new (SHELL_TYPE_MEDIA_MESSAGE,
                                          "source", shell_mpris_player_get_source (player),
                                          NULL);

  self->player = g_object_ref (player);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (media_message_apply_policy), self, G_CONNECT_SWAPPED);
  g_signal_connect_swapped (player, "changed", G_CALLBACK (media_message_update), self);
  media_message_update (self);

  return self;
}
