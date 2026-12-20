/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Content type sniffing for autorun: walks a newly mounted volume's folders
 * for a second and a half at most and names the kinds of files it mostly
 * holds (x-content/pictures, /audio, /video, /documents), for volumes whose
 * layout (a DCIM folder and the like) said nothing.
 *
 * Runs inside the shell. The folder reads and the content type guessing,
 * which reads the start of each file from untrusted media, run on GIO's
 * worker threads (GLocalFile has no native async enumeration, so GFile's
 * default implementations run the blocking calls there); the main thread
 * only counts the types it gets back, a hundred files per callback.
 * GNOME ran this in a separate D-Bus activated process
 * (gnome-shell-hotplug-sniffer).
 */
/*
 * Copyright (C) 1999, 2000, 2001 Eazel, Inc.
 * Copyright (C) 2011 Red Hat, Inc.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 * Author: Cosimo Cecchi <cosimoc@redhat.com>
 *
 * The code for crawling the directory hierarchy is based on
 * nautilus/libnautilus-private/nautilus-directory-async.c, with
 * the following copyright and author:
 *
 * Copyright (C) 1999, 2000, 2001 Eazel, Inc.
 * Author: Darin Adler <darin@bentspoon.com>
 */

#include "config.h"

#include <gdk-pixbuf/gdk-pixbuf.h>

#include "shell-mime-sniffer.h"

#define LOADER_ATTRS                            G_FILE_ATTRIBUTE_STANDARD_TYPE ","            G_FILE_ATTRIBUTE_STANDARD_NAME ","            G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE

/* How long the walk may take before it answers with what it counted */
#define WATCHDOG_TIMEOUT_MS 1500
#define DIRECTORY_LOAD_ITEMS_PER_CALLBACK 100
/* A second or third type is named too when this share of the files has it */
#define HIGH_SCORE_RATIO 0.10

#include <glib.h>

static const char * const docs_mimetypes[] = {
  "application/vnd.oasis.opendocument.text",
  "application/vnd.oasis.opendocument.presentation",
  "application/vnd.oasis.opendocument.spreadsheet",
  "application/msword",
  "application/vnd.ms-excel",
  "application/vnd.ms-powerpoint",
  "application/rtf",
  "application/pdf",
  "application/x-bzpdf",
  "application/x-gzpdf",
  "application/x-xzpdf",
  "application/postscript",
  "application/x-bzpostscript",
  "application/x-gzpostscript",
  "image/x-eps",
  "image/x-bzeps",
  "image/x-gzeps",
  "application/x-dvi",
  "application/x-bzdvi",
  "application/x-gzdvi",
  "image/vnd.djvu",
  "application/x-cbr",
  "application/x-cbz",
  "application/x-cb7",
  "application/x-cbt",
  NULL
};

static const char * const video_mimetypes[] = {
  "application/mxf",
  "application/ogg",
  "application/ram",
  "application/sdp",
  "application/vnd.ms-wpl",
  "application/vnd.rn-realmedia",
  "application/x-extension-m4a",
  "application/x-extension-mp4",
  "application/x-flash-video",
  "application/x-matroska",
  "application/x-netshow-channel",
  "application/x-ogg",
  "application/x-quicktimeplayer",
  "application/x-shorten",
  "image/vnd.rn-realpix",
  "image/x-pict",
  "misc/ultravox",
  "text/x-google-video-pointer",
  "video/3gpp",
  "video/dv",
  "video/fli",
  "video/flv",
  "video/mp2t",
  "video/mp4",
  "video/mp4v-es",
  "video/mpeg",
  "video/msvideo",
  "video/ogg",
  "video/quicktime",
  "video/vivo",
  "video/vnd.divx",
  "video/vnd.rn-realvideo",
  "video/vnd.vivo",
  "video/webm",
  "video/x-anim",
  "video/x-avi",
  "video/x-flc",
  "video/x-fli",
  "video/x-flic",
  "video/x-flv",
  "video/x-m4v",
  "video/x-matroska",
  "video/x-mpeg",
  "video/x-ms-asf",
  "video/x-ms-asx",
  "video/x-msvideo",
  "video/x-ms-wm",
  "video/x-ms-wmv",
  "video/x-ms-wmx",
  "video/x-ms-wvx",
  "video/x-nsv",
  "video/x-ogm+ogg",
  "video/x-theora+ogg",
  "video/x-totem-stream",
  NULL
};

static const char * const audio_mimetypes[] = {
  "audio/3gpp",
  "audio/ac3",
  "audio/AMR",
  "audio/AMR-WB",
  "audio/basic",
  "audio/flac",
  "audio/midi",
  "audio/mp2",
  "audio/mp4",
  "audio/mpeg",
  "audio/ogg",
  "audio/prs.sid",
  "audio/vnd.rn-realaudio",
  "audio/x-aiff",
  "audio/x-ape",
  "audio/x-flac",
  "audio/x-gsm",
  "audio/x-it",
  "audio/x-m4a",
  "audio/x-matroska",
  "audio/x-mod",
  "audio/x-mp3",
  "audio/x-mpeg",
  "audio/x-ms-asf",
  "audio/x-ms-asx",
  "audio/x-ms-wax",
  "audio/x-ms-wma",
  "audio/x-musepack",
  "audio/x-pn-aiff",
  "audio/x-pn-au",
  "audio/x-pn-wav",
  "audio/x-pn-windows-acm",
  "audio/x-realaudio",
  "audio/x-real-audio",
  "audio/x-sbc",
  "audio/x-speex",
  "audio/x-tta",
  "audio/x-wav",
  "audio/x-wavpack",
  "audio/x-vorbis",
  "audio/x-vorbis+ogg",
  "audio/x-xm",
  NULL
};

typedef enum {
  KIND_PICTURES,
  KIND_VIDEO,
  KIND_DOCUMENTS,
  KIND_AUDIO,
  N_KINDS
} ContentKind;

static const char * const kind_types[N_KINDS] = {
  [KIND_PICTURES] = "x-content/pictures",
  [KIND_VIDEO] = "x-content/video",
  [KIND_DOCUMENTS] = "x-content/documents",
  [KIND_AUDIO] = "x-content/audio",
};

/* Content type -> ContentKind + 1 */
static GHashTable *kind_table = NULL;

typedef struct {
  /* Cancelled by the watchdog or the caller's cancellable: stops the walk */
  GCancellable *stop;
  GCancellable *caller_cancellable;
  gulong caller_cancelled_id;
  guint watchdog_id;

  GFile *dir;
  GFileEnumerator *enumerator;
  GQueue subdirs;

  guint counts[N_KINDS];
  guint total;
} SniffState;

static void sniff_load_dir (GTask *task,
                            GFile *dir);

static void
add_types (const char * const *types,
           ContentKind         kind)
{
  for (guint i = 0; types[i]; i++)
    g_hash_table_insert (kind_table, (gpointer) types[i], GINT_TO_POINTER (kind + 1));
}

static void
ensure_kind_table (void)
{
  static gsize once = 0;

  if (g_once_init_enter (&once))
    {
      GSList *formats = gdk_pixbuf_get_formats ();

      kind_table = g_hash_table_new (g_str_hash, g_str_equal);

      /* Checked in GNOME's order, first match wins: pictures, video,
       * documents, audio */
      add_types (audio_mimetypes, KIND_AUDIO);
      add_types (docs_mimetypes, KIND_DOCUMENTS);
      add_types (video_mimetypes, KIND_VIDEO);

      for (GSList *l = formats; l; l = l->next)
        {
          g_auto (GStrv) types = gdk_pixbuf_format_get_mime_types (l->data);

          for (guint i = 0; types[i]; i++)
            g_hash_table_insert (kind_table, (gpointer) g_intern_string (types[i]),
                                 GINT_TO_POINTER (KIND_PICTURES + 1));
        }
      g_slist_free (formats);

      g_once_init_leave (&once, 1);
    }
}

static void
sniff_state_free (SniffState *state)
{
  g_clear_handle_id (&state->watchdog_id, g_source_remove);
  if (state->caller_cancellable)
    g_cancellable_disconnect (state->caller_cancellable, state->caller_cancelled_id);
  g_clear_object (&state->caller_cancellable);
  g_clear_object (&state->stop);
  g_clear_object (&state->dir);
  g_clear_object (&state->enumerator);
  g_queue_clear_full (&state->subdirs, g_object_unref);
  g_free (state);
}

typedef struct {
  ContentKind kind;
  double ratio;
} Score;

static int
compare_scores (gconstpointer a,
                gconstpointer b)
{
  const Score *score_a = a;
  const Score *score_b = b;

  if (score_a->ratio < score_b->ratio)
    return 1;
  if (score_a->ratio > score_b->ratio)
    return -1;
  return 0;
}

static void
sniff_return (GTask *task)
{
  SniffState *state = g_task_get_task_data (task);
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();

  g_clear_handle_id (&state->watchdog_id, g_source_remove);

  if (state->enumerator && !g_file_enumerator_is_closed (state->enumerator))
    g_file_enumerator_close_async (state->enumerator, G_PRIORITY_LOW, NULL, NULL, NULL);
  g_clear_object (&state->enumerator);

  if (state->total > 0)
    {
      /* GNOME's order before sorting; the sort is stable, so ties come out
       * as they did */
      Score scores[] = {
        { KIND_VIDEO, (double) state->counts[KIND_VIDEO] / state->total },
        { KIND_AUDIO, (double) state->counts[KIND_AUDIO] / state->total },
        { KIND_PICTURES, (double) state->counts[KIND_PICTURES] / state->total },
        { KIND_DOCUMENTS, (double) state->counts[KIND_DOCUMENTS] / state->total },
      };

      g_sort_array (scores, G_N_ELEMENTS (scores), sizeof (Score), (GCompareDataFunc) compare_scores, NULL);

      /* The most common kind, then up to two more that score high */
      g_strv_builder_add (builder, kind_types[scores[0].kind]);
      for (guint i = 1; i < 3 && scores[i].ratio >= HIGH_SCORE_RATIO; i++)
        g_strv_builder_add (builder, kind_types[scores[i].kind]);
    }

  g_task_return_pointer (task, g_strv_builder_end (builder), (GDestroyNotify) g_strfreev);
  g_object_unref (task);
}

static void
sniff_next_dir (GTask *task)
{
  SniffState *state = g_task_get_task_data (task);
  g_autoptr (GFile) next = g_queue_pop_head (&state->subdirs);

  g_clear_object (&state->dir);

  if (next)
    sniff_load_dir (task, next);
  else
    sniff_return (task);
}

static void
on_files (GObject      *source,
          GAsyncResult *result,
          gpointer      user_data)
{
  GTask *task = user_data;
  SniffState *state = g_task_get_task_data (task);
  GList *files;

  files = g_file_enumerator_next_files_finish (G_FILE_ENUMERATOR (source), result, NULL);

  for (GList *l = files; l; l = l->next)
    {
      GFileInfo *info = l->data;

      if (g_file_info_get_file_type (info) == G_FILE_TYPE_DIRECTORY)
        {
          g_queue_push_tail (&state->subdirs,
                             g_file_get_child (state->dir, g_file_info_get_name (info)));
        }
      else
        {
          const char *type = g_file_info_get_content_type (info);
          int kind = type ? GPOINTER_TO_INT (g_hash_table_lookup (kind_table, type)) : 0;

          if (kind > 0)
            {
              state->counts[kind - 1]++;
              state->total++;
            }
        }
    }

  if (g_cancellable_is_cancelled (state->stop))
    {
      g_list_free_full (files, g_object_unref);
      sniff_return (task);
      return;
    }

  if (files)
    {
      g_file_enumerator_next_files_async (state->enumerator, DIRECTORY_LOAD_ITEMS_PER_CALLBACK,
                                          G_PRIORITY_LOW, state->stop, on_files, task);
    }
  else
    {
      g_file_enumerator_close_async (state->enumerator, G_PRIORITY_LOW, NULL, NULL, NULL);
      g_clear_object (&state->enumerator);
      sniff_next_dir (task);
    }

  g_list_free_full (files, g_object_unref);
}

static void
on_enumerated (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  GTask *task = user_data;
  SniffState *state = g_task_get_task_data (task);

  state->enumerator = g_file_enumerate_children_finish (G_FILE (source), result, NULL);

  if (g_cancellable_is_cancelled (state->stop))
    sniff_return (task);
  else if (!state->enumerator)
    sniff_next_dir (task); /* unreadable: skip it, as GNOME did */
  else
    g_file_enumerator_next_files_async (state->enumerator, DIRECTORY_LOAD_ITEMS_PER_CALLBACK,
                                        G_PRIORITY_LOW, state->stop, on_files, task);
}

static void
sniff_load_dir (GTask *task,
                GFile *dir)
{
  SniffState *state = g_task_get_task_data (task);

  state->dir = g_object_ref (dir);
  g_file_enumerate_children_async (dir, LOADER_ATTRS, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                   G_PRIORITY_LOW, state->stop, on_enumerated, task);
}

static void
on_root_info (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  GTask *task = user_data;
  SniffState *state = g_task_get_task_data (task);
  g_autoptr (GFileInfo) info = NULL;
  g_autoptr (GError) error = NULL;

  info = g_file_query_info_finish (G_FILE (source), result, &error);
  if (g_cancellable_is_cancelled (state->stop))
    {
      /* Out of time before the walk began: nothing counted. A caller's
       * cancel makes the task fail with G_IO_ERROR_CANCELLED */
      sniff_return (task);
      return;
    }

  if (!info)
    {
      g_task_return_error (task, g_steal_pointer (&error));
      g_object_unref (task);
      return;
    }

  if (g_file_info_get_file_type (info) != G_FILE_TYPE_DIRECTORY)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY, "Not a directory");
      g_object_unref (task);
      return;
    }

  sniff_load_dir (task, G_FILE (source));
}

static void
on_watchdog (gpointer user_data)
{
  SniffState *state = user_data;

  state->watchdog_id = 0;
  g_cancellable_cancel (state->stop);
}

static void
on_caller_cancelled (GCancellable *cancellable,
                     gpointer      user_data)
{
  g_cancellable_cancel (G_CANCELLABLE (user_data));
}

/**
 * shell_mime_sniffer_sniff_async:
 * @root: the mounted volume's root folder
 * @cancellable: (nullable): cancels the sniff; it then fails with
 *   %G_IO_ERROR_CANCELLED
 *
 * Walks @root's folders, breadth first and without following symlinks,
 * for up to 1.5 s, and answers with the content types (x-content/...) the
 * files it reached mostly have: the most common kind, then up to two more
 * that each make up a tenth of the recognised files. A walk that finds no
 * picture, audio, video or document answers with an empty list.
 */
void
shell_mime_sniffer_sniff_async (GFile               *root,
                                GCancellable        *cancellable,
                                GAsyncReadyCallback  callback,
                                gpointer             user_data)
{
  GTask *task;
  SniffState *state;

  ensure_kind_table ();

  task = g_task_new (NULL, cancellable, callback, user_data);
  g_task_set_source_tag (task, shell_mime_sniffer_sniff_async);

  state = g_new0 (SniffState, 1);
  g_queue_init (&state->subdirs);
  state->stop = g_cancellable_new ();
  g_task_set_task_data (task, state, (GDestroyNotify) sniff_state_free);

  if (cancellable)
    {
      state->caller_cancellable = g_object_ref (cancellable);
      state->caller_cancelled_id = g_cancellable_connect (cancellable, G_CALLBACK (on_caller_cancelled),
                                                          g_object_ref (state->stop), g_object_unref);
    }

  state->watchdog_id = g_timeout_add_once (WATCHDOG_TIMEOUT_MS, on_watchdog, state);
  g_source_set_name_by_id (state->watchdog_id, "[nitronic-shell] mime sniffer watchdog");

  g_file_query_info_async (root, G_FILE_ATTRIBUTE_STANDARD_TYPE, G_FILE_QUERY_INFO_NONE,
                           G_PRIORITY_DEFAULT, state->stop, on_root_info, task);
}

/**
 * shell_mime_sniffer_sniff_finish:
 *
 * Returns: (transfer full): the content types, most common first
 */
char **
shell_mime_sniffer_sniff_finish (GAsyncResult  *result,
                                 GError       **error)
{
  g_return_val_if_fail (g_task_is_valid (result, NULL), NULL);

  return g_task_propagate_pointer (G_TASK (result), error);
}
