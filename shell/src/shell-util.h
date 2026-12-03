/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>
#include <clutter/clutter.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <meta/meta-cursor-tracker.h>
#include <meta/meta-window-actor.h>
#include <meta/workspace.h>
#include <st/st.h>

G_BEGIN_DECLS

static inline double
shell_util_lerp (double start,
                 double end,
                 double progress)
{
  return start + progress * (end - start);
}

/* Whether @actor (the default direction when %NULL) lays out right to left */
static inline gboolean
shell_util_is_rtl (ClutterActor *actor)
{
  ClutterTextDirection direction = actor ? clutter_actor_get_text_direction (actor)
                                         : clutter_get_default_text_direction ();

  return direction == CLUTTER_TEXT_DIRECTION_RTL;
}

void     shell_util_set_hidden_from_pick       (ClutterActor     *actor,
                                                gboolean          hidden);

gboolean shell_util_workspace_is_active        (MetaWorkspace    *workspace);

void     shell_util_set_item_selected          (StWidget         *item,
                                                gboolean          selected);

void     shell_util_get_inner_size             (ClutterActor       *container,
                                                const MtkRectangle *area,
                                                float              *width,
                                                float              *height);

int      shell_util_get_week_start             (void);

const char *shell_util_translate_time_string   (const char *str);

char    *shell_util_format_time                (GDateTime *time,
                                                gboolean   time_only,
                                                gboolean   ampm);
char    *shell_util_format_date                (GDateTime  *date,
                                                const char *format);

StLabel *shell_util_new_wrapping_label         (const char *style_class);
void     shell_util_sync_grid_spacing          (StWidget          *container,
                                                ClutterGridLayout *layout);
void     shell_util_cairo_set_source_color     (cairo_t         *cr,
                                                const CoglColor *color);

gboolean shell_write_string_to_stream          (GOutputStream    *stream,
                                                const char       *str,
                                                GError          **error);

void     shell_util_touch_file_async           (GFile               *file,
                                                GAsyncReadyCallback  callback,
                                                gpointer             user_data);
gboolean shell_util_touch_file_finish          (GFile               *file,
                                                GAsyncResult        *res,
                                                GError             **error);

GdkPixbuf *shell_util_create_pixbuf_from_data (const guchar      *data,
                                               gsize              len,
                                               GdkColorspace      colorspace,
                                               gboolean           has_alpha,
                                               int                bits_per_sample,
                                               int                width,
                                               int                height,
                                               int                rowstride);

void shell_util_check_cloexec_fds (void);

void   shell_util_start_systemd_unit          (const char           *unit,
                                               const char           *mode,
                                               GCancellable         *cancellable,
                                               GAsyncReadyCallback   callback,
                                               gpointer              user_data);
gboolean shell_util_start_systemd_unit_finish (GAsyncResult         *res,
                                               GError              **error);

void  shell_util_stop_systemd_unit           (const char           *unit,
                                              const char           *mode,
                                              GCancellable         *cancellable,
                                              GAsyncReadyCallback   callback,
                                              gpointer              user_data);
gboolean shell_util_stop_systemd_unit_finish (GAsyncResult         *res,
                                              GError              **error);

void shell_util_systemd_unit_exists (const gchar         *unit,
                                     GCancellable        *cancellable,
                                     GAsyncReadyCallback  callback,
                                     gpointer             user_data);
gboolean shell_util_systemd_unit_exists_finish (GAsyncResult  *res,
                                                GError       **error);

void shell_util_sd_notify (void);

gboolean shell_util_has_x11_display_extension (MetaDisplay *display,
                                               const char  *extension);

char *shell_util_get_translated_folder_name (const char *name);

GDBusInterfaceInfo *shell_util_lookup_dbus_interface (const char *name);

GVariant *shell_util_dbus_proxy_get_property (GDBusProxy         *proxy,
                                              const char         *name,
                                              const GVariantType *type);
gboolean  shell_util_dbus_proxy_get_boolean  (GDBusProxy *proxy,
                                              const char *name);
gboolean  shell_util_dbus_proxy_get_int32    (GDBusProxy *proxy,
                                              const char *name,
                                              int        *out);
char *    shell_util_dbus_proxy_dup_string   (GDBusProxy *proxy,
                                              const char *name);

GPid shell_util_spawn_async_with_pipes_and_fds (const char          *working_directory,
                                                const char * const  *argv,
                                                const char * const  *envp,
                                                GSpawnFlags          flags,
                                                int                  stdin_fd,
                                                int                  stdout_fd,
                                                int                  stderr_fd,
                                                const int           *source_fds,
                                                const int           *target_fds,
                                                size_t               n_fds,
                                                int                 *stdin_pipe_out,
                                                int                 *stdout_pipe_out,
                                                int                 *stderr_pipe_out,
                                                GError             **error);

GPid shell_util_spawn_async_with_pipes (const char          *working_directory,
                                        const char * const  *argv,
                                        const char * const  *envp,
                                        GSpawnFlags          flags,
                                        int                 *standard_input,
                                        int                 *standard_output,
                                        int                 *standard_error,
                                        GError             **error);

GPid shell_util_spawn_async (const char          *working_directory,
                             const char * const  *argv,
                             const char * const  *envp,
                             GSpawnFlags          flags,
                             GError             **error);

gboolean shell_util_try_spawn (const char * const  *argv,
                               GError             **error);

int shell_util_version_compare (const char *version1,
                                const char *version2);

G_END_DECLS
