/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The autorun content sniffer (shell-mime-sniffer.c) on folder trees built in
 * a temporary folder: which x-content types a volume's files name, in what
 * order, how deep it looks, what it doesn't follow, and how it fails. */
#include "config.h"

#include <unistd.h>

#include <glib/gstdio.h>

#include "shell-mime-sniffer.h"

/* Real file starts, so the guess agrees by name and by content */
static const guint8 jpeg_bytes[] = { 0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01 };
static const guint8 flac_bytes[] = { 'f', 'L', 'a', 'C', 0x00, 0x00, 0x00, 0x22 };
static const guint8 webm_bytes[] = { 0x1a, 0x45, 0xdf, 0xa3, 0x9f, 0x42, 0x86, 0x81, 0x01,
                                     0x42, 0x82, 0x84, 'w', 'e', 'b', 'm' };
static const guint8 pdf_bytes[] = { '%', 'P', 'D', 'F', '-', '1', '.', '4', '\n' };
static const guint8 text_bytes[] = { 'h', 'e', 'l', 'l', 'o', '\n' };

typedef struct {
  char *root;
} Fixture;

static void
fixture_setup (Fixture       *fixture,
               gconstpointer  data)
{
  g_autoptr (GError) error = NULL;

  fixture->root = g_dir_make_tmp ("mime-sniffer-XXXXXX", &error);
  g_assert_no_error (error);
}

static void
remove_tree (const char *path)
{
  GDir *dir = g_dir_open (path, 0, NULL);
  const char *name;

  if (dir)
    {
      while ((name = g_dir_read_name (dir)))
        {
          g_autofree char *child = g_build_filename (path, name, NULL);

          if (g_file_test (child, G_FILE_TEST_IS_DIR) && !g_file_test (child, G_FILE_TEST_IS_SYMLINK))
            remove_tree (child);
          else
            g_unlink (child);
        }
      g_dir_close (dir);
    }
  g_rmdir (path);
}

static void
fixture_teardown (Fixture       *fixture,
                  gconstpointer  data)
{
  remove_tree (fixture->root);
  g_free (fixture->root);
}

static void
write_files (Fixture      *fixture,
             const char   *folder,
             const char   *ext,
             const guint8 *bytes,
             gsize         len,
             guint         count)
{
  g_autofree char *dir = g_build_filename (fixture->root, folder, NULL);
  g_autoptr (GError) error = NULL;

  g_assert_cmpint (g_mkdir_with_parents (dir, 0755), ==, 0);

  for (guint i = 0; i < count; i++)
    {
      g_autofree char *name = g_strdup_printf ("file%u.%s", i, ext);
      g_autofree char *path = g_build_filename (dir, name, NULL);

      g_file_set_contents (path, (const char *) bytes, len, &error);
      g_assert_no_error (error);
    }
}

typedef struct {
  gboolean done;
  char **types;
  GError *error;
} Result;

static void
on_sniffed (GObject      *source,
            GAsyncResult *result,
            gpointer      user_data)
{
  Result *res = user_data;

  g_assert_null (source);
  res->types = shell_mime_sniffer_sniff_finish (result, &res->error);
  res->done = TRUE;
}

static void
sniff_path (const char   *path,
            GCancellable *cancellable,
            Result       *res)
{
  g_autoptr (GFile) root = g_file_new_for_path (path);

  shell_mime_sniffer_sniff_async (root, cancellable, on_sniffed, res);
  while (!res->done)
    g_main_context_iteration (NULL, TRUE);
}

static void
assert_types (Fixture    *fixture,
              const char *expected)
{
  Result res = { 0 };
  g_autofree char *joined = NULL;

  sniff_path (fixture->root, NULL, &res);
  g_assert_no_error (res.error);
  g_assert_nonnull (res.types);

  joined = g_strjoinv (",", res.types);
  g_assert_cmpstr (joined, ==, expected);
  g_strfreev (res.types);
}

static void
test_mime_database (void)
{
  g_autofree char *jpeg = g_content_type_guess ("x.jpg", jpeg_bytes, sizeof jpeg_bytes, NULL);

  /* Everything below rests on the shared-mime-info database: without it every
   * file reads as application/octet-stream and the sniffer names nothing */
  g_assert_cmpstr (jpeg, ==, "image/jpeg");
}

static void
test_camera_card (Fixture       *fixture,
                  gconstpointer  data)
{
  /* A camera's card: pictures in DCIM's subfolders, nothing at the top */
  write_files (fixture, "DCIM/100CANON", "jpg", jpeg_bytes, sizeof jpeg_bytes, 12);
  write_files (fixture, "DCIM/101CANON", "jpg", jpeg_bytes, sizeof jpeg_bytes, 3);
  write_files (fixture, "MISC", "txt", text_bytes, sizeof text_bytes, 4);

  assert_types (fixture, "x-content/pictures");
}

static void
test_music_stick (Fixture       *fixture,
                  gconstpointer  data)
{
  write_files (fixture, "Music/Artist/Album", "flac", flac_bytes, sizeof flac_bytes, 20);
  /* 1 in 21: under a tenth, so not named */
  write_files (fixture, "Music", "pdf", pdf_bytes, sizeof pdf_bytes, 1);

  assert_types (fixture, "x-content/audio");
}

static void
test_mixed (Fixture       *fixture,
            gconstpointer  data)
{
  /* Most common first, then up to two more that make up a tenth each; a tie
   * keeps GNOME's order (video, audio, pictures, documents) */
  write_files (fixture, "a", "webm", webm_bytes, sizeof webm_bytes, 6);
  write_files (fixture, "b", "jpg", jpeg_bytes, sizeof jpeg_bytes, 3);
  write_files (fixture, "c", "flac", flac_bytes, sizeof flac_bytes, 3);
  write_files (fixture, "d", "pdf", pdf_bytes, sizeof pdf_bytes, 3);

  assert_types (fixture, "x-content/video,x-content/audio,x-content/pictures");
}

static void
test_nothing_known (Fixture       *fixture,
                    gconstpointer  data)
{
  write_files (fixture, "notes", "txt", text_bytes, sizeof text_bytes, 5);

  assert_types (fixture, "");
}

static void
test_symlinks_not_followed (Fixture       *fixture,
                            gconstpointer  data)
{
  g_autofree char *outside = g_dir_make_tmp ("mime-sniffer-outside-XXXXXX", NULL);
  g_autofree char *pics = g_build_filename (outside, "pics", NULL);
  g_autofree char *link = g_build_filename (fixture->root, "pics", NULL);
  g_autofree char *loop = g_build_filename (fixture->root, "docs", "loop", NULL);

  g_assert_nonnull (outside);
  g_assert_cmpint (g_mkdir_with_parents (pics, 0755), ==, 0);
  for (guint i = 0; i < 10; i++)
    {
      g_autofree char *name = g_strdup_printf ("p%u.jpg", i);
      g_autofree char *path = g_build_filename (pics, name, NULL);

      g_assert_true (g_file_set_contents (path, (const char *) jpeg_bytes, sizeof jpeg_bytes, NULL));
    }

  /* A link out of the volume and a link back to its root: neither is walked */
  write_files (fixture, "docs", "pdf", pdf_bytes, sizeof pdf_bytes, 2);
  g_assert_cmpint (symlink (pics, link), ==, 0);
  g_assert_cmpint (symlink (fixture->root, loop), ==, 0);

  assert_types (fixture, "x-content/documents");

  remove_tree (outside);
}

static void
test_not_a_folder (Fixture       *fixture,
                   gconstpointer  data)
{
  g_autofree char *file = g_build_filename (fixture->root, "file0.jpg", NULL);
  Result res = { 0 };

  write_files (fixture, ".", "jpg", jpeg_bytes, sizeof jpeg_bytes, 1);
  sniff_path (file, NULL, &res);
  g_assert_error (res.error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
  g_assert_null (res.types);
  g_clear_error (&res.error);
}

static void
test_missing (Fixture       *fixture,
              gconstpointer  data)
{
  g_autofree char *gone = g_build_filename (fixture->root, "gone", NULL);
  Result res = { 0 };

  sniff_path (gone, NULL, &res);
  g_assert_error (res.error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
  g_clear_error (&res.error);
}

static void
test_cancelled (Fixture       *fixture,
                gconstpointer  data)
{
  g_autoptr (GCancellable) cancellable = g_cancellable_new ();
  g_autoptr (GFile) root = NULL;
  Result res = { 0 };

  write_files (fixture, "DCIM", "jpg", jpeg_bytes, sizeof jpeg_bytes, 5);

  /* Cancelled while the walk is under way, as the shell does when autorun
   * stops (a lock, a logout): the caller hears CANCELLED, not a partial answer */
  root = g_file_new_for_path (fixture->root);
  shell_mime_sniffer_sniff_async (root, cancellable, on_sniffed, &res);
  g_cancellable_cancel (cancellable);
  while (!res.done)
    g_main_context_iteration (NULL, TRUE);

  g_assert_error (res.error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_assert_null (res.types);
  g_clear_error (&res.error);
}

typedef struct {
  guint ticks;
  gint64 last;
  gint64 longest_gap;
} Ticker;

static gboolean
on_tick (gpointer data)
{
  Ticker *ticker = data;
  gint64 now = g_get_monotonic_time ();

  if (ticker->last)
    ticker->longest_gap = MAX (ticker->longest_gap, now - ticker->last);
  ticker->last = now;
  ticker->ticks++;
  return G_SOURCE_CONTINUE;
}

static void
test_main_loop_free (Fixture       *fixture,
                     gconstpointer  data)
{
  Ticker ticker = { 0 };
  Result res = { 0 };
  guint id;

  /* A large volume: the main loop keeps running while it is read, since the
   * reads and guesses happen on GIO's worker threads and the main thread only
   * counts a hundred answers at a time */
  for (guint i = 0; i < 40; i++)
    {
      g_autofree char *folder = g_strdup_printf ("DCIM/%03u", i);

      write_files (fixture, folder, "jpg", jpeg_bytes, sizeof jpeg_bytes, 50);
    }

  id = g_timeout_add (1, on_tick, &ticker);
  sniff_path (fixture->root, NULL, &res);
  g_source_remove (id);

  g_assert_no_error (res.error);
  g_assert_cmpstr (res.types[0], ==, "x-content/pictures");
  g_assert_cmpuint (ticker.ticks, >, 0);
  /* Generous for a loaded builder; a walk on the main thread would hold it
   * for the whole read */
  g_assert_cmpint (ticker.longest_gap, <, 500 * G_TIME_SPAN_MILLISECOND);
  g_test_message ("%u ticks, longest main loop gap %" G_GINT64_FORMAT " us",
                  ticker.ticks, ticker.longest_gap);
  g_strfreev (res.types);
}

int
main (int    argc,
      char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/mime-sniffer/mime-database", test_mime_database);

#define ADD(path, fn) g_test_add ("/mime-sniffer/" path, Fixture, NULL, fixture_setup, fn, fixture_teardown)
  ADD ("camera-card", test_camera_card);
  ADD ("music-stick", test_music_stick);
  ADD ("mixed", test_mixed);
  ADD ("nothing-known", test_nothing_known);
  ADD ("symlinks-not-followed", test_symlinks_not_followed);
  ADD ("not-a-folder", test_not_a_folder);
  ADD ("missing", test_missing);
  ADD ("cancelled", test_cancelled);
  ADD ("main-loop-free", test_main_loop_free);
#undef ADD

  return g_test_run ();
}
