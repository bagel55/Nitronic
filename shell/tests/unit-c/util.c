/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ported from GNOME Shell's JavaScript unit tests: markup fixing, finding URLs
 * in notifications, highlighting search terms and comparing versions. */
#include "config.h"

#include <pango/pango.h>

#include "shell-message.h"
#include "shell-message-private.h"
#include "shell-search-private.h"
#include "shell-util.h"

static gboolean
markup_is_valid (const char *markup)
{
  return pango_parse_markup (markup, -1, 0, NULL, NULL, NULL, NULL);
}

typedef struct
{
  const char *text;
  const char *converted; /* NULL: only has to parse */
  const char *escaped;   /* NULL: only has to parse */
} MarkupCase;

static const MarkupCase markup_cases[] = {
  /* does not do anything on no markup */
  { "foo", "foo", "foo" },
  /* converts and escapes bold markup */
  { "<b>foo</b>", NULL, "&lt;b&gt;foo&lt;/b&gt;" },
  /* converts and escapes italic markup */
  { "something <i>foo</i>", NULL, "something &lt;i&gt;foo&lt;/i&gt;" },
  /* converts and escapes underlined markup */
  { "<u>foo</u> something", NULL, "&lt;u&gt;foo&lt;/u&gt; something" },
  /* converts and escapes non-nested bold italic and underline markup */
  { "<b>bold</b> <i>italic <u>and underlined</u></i>", NULL, "&lt;b&gt;bold&lt;/b&gt; &lt;i&gt;italic &lt;u&gt;and underlined&lt;/u&gt;&lt;/i&gt;" },
  /* converts and escapes ampersands */
  { "this &amp; that", NULL, "this &amp;amp; that" },
  /* converts and escapes < */
  { "this &lt; that", NULL, "this &amp;lt; that" },
  /* converts and escapes > */
  { "this &lt; that &gt; the other", NULL, "this &amp;lt; that &amp;gt; the other" },
  /* converts and escapes HTML markup inside escaped tags */
  { "this &lt;<i>that</i>&gt;", NULL, "this &amp;lt;&lt;i&gt;that&lt;/i&gt;&amp;gt;" },
  /* converts and escapes angle brackets within HTML markup */
  { "<b>this</b> > <i>that</i>", NULL, "&lt;b&gt;this&lt;/b&gt; &gt; &lt;i&gt;that&lt;/i&gt;" },
  /* converts and escapes markup whilst still keeping an unrecognized entity */
  { "<b>smile</b> &#9786;!", NULL, "&lt;b&gt;smile&lt;/b&gt; &amp;#9786;!" },
  /* converts and escapes markup and a stray ampersand */
  { "<b>this</b> & <i>that</i>", "<b>this</b> &amp; <i>that</i>", "&lt;b&gt;this&lt;/b&gt; &amp; &lt;i&gt;that&lt;/i&gt;" },
  /* converts and escapes a stray < */
  { "this < that", "this &lt; that", "this &lt; that" },
  /* converts and escapes markup with a stray < */
  { "<b>this</b> < <i>that</i>", "<b>this</b> &lt; <i>that</i>", "&lt;b&gt;this&lt;/b&gt; &lt; &lt;i&gt;that&lt;/i&gt;" },
  /* converts and escapes stray less than and greater than characters that do not form tags */
  { "this < that > the other", "this &lt; that > the other", "this &lt; that &gt; the other" },
  /* converts and escapes stray less than and greater than characters next to HTML markup tags */
  { "this <<i>that</i>>", "this &lt;<i>that</i>>", "this &lt;&lt;i&gt;that&lt;/i&gt;&gt;" },
  /* converts and escapes angle brackets around unknown tags */
  { "<unknown>tag</unknown>", "&lt;unknown>tag&lt;/unknown>", "&lt;unknown&gt;tag&lt;/unknown&gt;" },
  /* converts and escapes angle brackets around unknown tags where the first letter might otherwise be valid HTML markup */
  { "<bunknown>tag</bunknown>", "&lt;bunknown>tag&lt;/bunknown>", "&lt;bunknown&gt;tag&lt;/bunknown&gt;" },
  /* converts good tags but escapes bad tags */
  { "<i>known</i> and <unknown>tag</unknown>", "<i>known</i> and &lt;unknown>tag&lt;/unknown>", "&lt;i&gt;known&lt;/i&gt; and &lt;unknown&gt;tag&lt;/unknown&gt;" },
  /* completely escapes mismatched tags where the mismatch is at the beginning */
  { "<b>in<i>com</i>plete", "&lt;b&gt;in&lt;i&gt;com&lt;/i&gt;plete", "&lt;b&gt;in&lt;i&gt;com&lt;/i&gt;plete" },
  /* completely escapes mismatched tags where the mismatch is at the end */
  { "in<i>com</i>plete</b>", "in&lt;i&gt;com&lt;/i&gt;plete&lt;/b&gt;", "in&lt;i&gt;com&lt;/i&gt;plete&lt;/b&gt;" },
  /* escapes all tags where there are attributes */
  { "<b>good</b> and <b style='bad'>bad</b>", "&lt;b&gt;good&lt;/b&gt; and &lt;b style=&apos;bad&apos;&gt;bad&lt;/b&gt;", "&lt;b&gt;good&lt;/b&gt; and &lt;b style=&apos;bad&apos;&gt;bad&lt;/b&gt;" },
  /* escapes all tags where syntax is invalid */
  { "<b>unrecognized</b stuff>", "&lt;b&gt;unrecognized&lt;/b stuff&gt;", "&lt;b&gt;unrecognized&lt;/b stuff&gt;" },
  /* escapes completely mismatched tags */
  { "<b>mismatched</i>", "&lt;b&gt;mismatched&lt;/i&gt;", "&lt;b&gt;mismatched&lt;/i&gt;" },
  /* escapes mismatched tags where the first character is mismatched */
  { "<b>mismatched/unknown</bunknown>", "&lt;b&gt;mismatched/unknown&lt;/bunknown&gt;", "&lt;b&gt;mismatched/unknown&lt;/bunknown&gt;" },
};

static void
test_fix_markup (void)
{
  for (guint i = 0; i < G_N_ELEMENTS (markup_cases); i++)
    {
      const MarkupCase *c = &markup_cases[i];
      g_autofree char *converted = shell_util_fix_markup (c->text, TRUE);
      g_autofree char *escaped = shell_util_fix_markup (c->text, FALSE);

      g_assert_true (markup_is_valid (converted));
      if (c->converted)
        g_assert_cmpstr (converted, ==, c->converted);
      g_assert_true (markup_is_valid (escaped));
      if (c->escaped)
        g_assert_cmpstr (escaped, ==, c->escaped);
    }
}

typedef struct
{
  const char *url;
  int pos; /* in characters */
} UrlFound;

typedef struct
{
  const char *input;
  UrlFound found[3];
} UrlCase;

static const UrlCase url_cases[] = {
  { "This is a test", { { NULL, 0 } } },
  { "This is http://www.gnome.org a test", { { "http://www.gnome.org", 8 } } },
  { "This is http://www.gnome.org", { { "http://www.gnome.org", 8 } } },
  { "http://www.gnome.org a test", { { "http://www.gnome.org", 0 } } },
  { "http://www.gnome.org", { { "http://www.gnome.org", 0 } } },
  { "Go to http://www.gnome.org.", { { "http://www.gnome.org", 6 } } },
  { "Go to http://www.gnome.org/.", { { "http://www.gnome.org/", 6 } } },
  { "(Go to http://www.gnome.org!)", { { "http://www.gnome.org", 7 } } },
  { "Use GNOME (http://www.gnome.org).", { { "http://www.gnome.org", 11 } } },
  { "This is a http://www.gnome.org/path test.", { { "http://www.gnome.org/path", 10 } } },
  { "This is a www.gnome.org scheme-less test.", { { "www.gnome.org", 10 } } },
  { "This is a www.gnome.org/scheme-less test.", { { "www.gnome.org/scheme-less", 10 } } },
  { "This is a gnome.org/scheme-less test without www.", { { "gnome.org/scheme-less", 10 } } },
  { "This is a status.gnome.org/scheme-less test.", { { "status.gnome.org/scheme-less", 10 } } },
  { "This is a http://www.gnome.org:99/port test.", { { "http://www.gnome.org:99/port", 10 } } },
  { "This is an ftp://www.gnome.org/ test.", { { "ftp://www.gnome.org/", 11 } } },
  { "https://www.gnome.org/(some_url,_with_very_unusual_characters)", { { "https://www.gnome.org/(some_url,_with_very_unusual_characters)", 0 } } },
  { "https://www.gnome.org/(some_url_with_unbalanced_parenthesis", { { "https://www.gnome.org/", 0 } } },
  { "https://www.gnome.org/‎ plus trailing junk", { { "https://www.gnome.org/", 0 } } },
  { "Visit http://www.gnome.org/ and http://developer.gnome.org", { { "http://www.gnome.org/", 6 }, { "http://developer.gnome.org", 32 } } },
  { "This is not.a.domain test.", { { NULL, 0 } } },
  { "This is not:a.url test.", { { NULL, 0 } } },
  { "This is not:/a.url/ test.", { { NULL, 0 } } },
  { "This is not:/a.url/ test.", { { NULL, 0 } } },
  { "This is not@a.url/ test.", { { NULL, 0 } } },
  { "This is surely@not.a/url test.", { { NULL, 0 } } },
  { "This is not..aa/url test.", { { NULL, 0 } } },
  { "This is ..not/a-url test.", { { NULL, 0 } } },
  { "This is .absolutely.not/a-url test.", { { NULL, 0 } } },
};

static void
test_find_urls (void)
{
  for (guint i = 0; i < G_N_ELEMENTS (url_cases); i++)
    {
      const UrlCase *c = &url_cases[i];
      g_autoptr (GArray) urls = _shell_message_find_urls (c->input);
      guint n_expected = 0;

      while (n_expected < G_N_ELEMENTS (c->found) && c->found[n_expected].url)
        n_expected++;

      g_assert_cmpuint (urls->len, ==, n_expected);
      for (guint j = 0; j < urls->len; j++)
        {
          ShellUrlMatch *match = &g_array_index (urls, ShellUrlMatch, j);
          g_autofree char *url = g_strndup (c->input + match->start, match->end - match->start);

          g_assert_cmpstr (url, ==, c->found[j].url);
          g_assert_cmpint (g_utf8_pointer_to_offset (c->input, c->input + match->start), ==,
                           c->found[j].pos);
        }
    }
}

typedef struct
{
  const char *input;
  gboolean no_terms;
  const char *terms[5];
  const char *output;
} HighlightCase;

static const HighlightCase highlight_cases[] = {
  { "abc cba", TRUE, { NULL }, "abc cba" },
  { "abc cba", FALSE, { NULL }, "abc cba" },
  { "abc cba", FALSE, { "", NULL }, "abc cba" },
  { "abc cba", FALSE, { "a", NULL }, "<b>a</b>bc cb<b>a</b>" },
  { "abc cba", FALSE, { "a", "a", NULL }, "<b>a</b>bc cb<b>a</b>" },
  { "CaSe InSenSiTiVe", FALSE, { "cas", "sens", NULL }, "<b>CaS</b>e In<b>SenS</b>iTiVe" },
  { "This contains the < character", TRUE, { NULL }, "This contains the &lt; character" },
  { "Don't", FALSE, { "t", NULL }, "Don&apos;<b>t</b>" },
  { "Don't", FALSE, { "n't", NULL }, "Do<b>n&apos;t</b>" },
  { "Don't", FALSE, { "o", "t", NULL }, "D<b>o</b>n&apos;<b>t</b>" },
  { "salt&pepper", FALSE, { "salt", NULL }, "<b>salt</b>&amp;pepper" },
  { "salt&pepper", FALSE, { "salt", "alt", NULL }, "<b>salt</b>&amp;pepper" },
  { "salt&pepper", FALSE, { "pepper", NULL }, "salt&amp;<b>pepper</b>" },
  { "salt&pepper", FALSE, { "salt", "pepper", NULL }, "<b>salt</b>&amp;<b>pepper</b>" },
  { "salt&pepper", FALSE, { "t", "p", NULL }, "sal<b>t</b>&amp;<b>p</b>e<b>p</b><b>p</b>er" },
  { "salt&pepper", FALSE, { "t", "&", "p", NULL }, "sal<b>t</b><b>&amp;</b><b>p</b>e<b>p</b><b>p</b>er" },
  { "salt&pepper", FALSE, { "e", NULL }, "salt&amp;p<b>e</b>pp<b>e</b>r" },
  { "salt&pepper", FALSE, { "&a", "&am", "&amp", "&amp;", NULL }, "salt&amp;pepper" },
  { "&&&&&", FALSE, { "a", NULL }, "&amp;&amp;&amp;&amp;&amp;" },
  { "&;&;&;&;&;", FALSE, { "a", NULL }, "&amp;;&amp;;&amp;;&amp;;&amp;;" },
  { "&;&;&;&;&;", FALSE, { ";", NULL }, "&amp;<b>;</b>&amp;<b>;</b>&amp;<b>;</b>&amp;<b>;</b>&amp;<b>;</b>" },
  { "&amp;", FALSE, { "a", NULL }, "&amp;<b>a</b>mp;" },
};

/* g_markup_escape_text() writes an apostrophe as &#39;, GNOME's
 * JavaScript as &apos;; Pango reads both the same. */
static char *
normalize_apostrophes (const char *markup)
{
  g_autoptr (GString) string = g_string_new (markup);

  g_string_replace (string, "&#39;", "&apos;", 0);
  return g_strdup (string->str);
}

static void
test_highlighter (void)
{
  for (guint i = 0; i < G_N_ELEMENTS (highlight_cases); i++)
    {
      const HighlightCase *c = &highlight_cases[i];
      g_autoptr (GRegex) highlighter =
        _shell_search_highlighter_new (c->no_terms ? NULL : (GStrv) c->terms);
      g_autofree char *output = _shell_search_highlight_terms (highlighter, c->input);
      g_autofree char *normalized = normalize_apostrophes (output);

      g_assert_cmpstr (normalized, ==, c->output);
      g_assert_true (markup_is_valid (output));
    }
}

static void
test_version_compare (void)
{
  g_assert_cmpint (shell_util_version_compare ("40", "40"), ==, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "42"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.0", "40.1"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("42", "40"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40.1", "40.0"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("3.38.0", "40"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "3.38.0"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40.beta", "40"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.alpha", "40"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.rc", "40"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "40.beta"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "40.alpha"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "40.rc"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40.alpha", "40.beta"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.beta", "40.rc"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.rc", "40.0"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.1", "40"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40.alpha.1", "40.alpha"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40.beta.1.1", "40.beta.1"), >, 0);
  g_assert_cmpint (shell_util_version_compare ("40", "40.1"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.alpha", "40.alpha.1"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("40.beta.1", "40.beta.1.1"), <, 0);
  g_assert_cmpint (shell_util_version_compare ("", "40"), <, 0);
}

int
main (int    argc,
      char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/util/fix-markup", test_fix_markup);
  g_test_add_func ("/util/find-urls", test_find_urls);
  g_test_add_func ("/util/highlighter", test_highlighter);
  g_test_add_func ("/util/version-compare", test_version_compare);

  return g_test_run ();
}
