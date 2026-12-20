/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Text input: the input method that connects text fields to IBus, and the
 * on-screen keyboard that appears for touch input or when enabled in the
 * accessibility settings. Replaces js/ui/keyboard.js.
 */

#include "config.h"

#include <clutter/clutter-pango.h>
#include <ibus.h>
#include <json-glib/json-glib.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/window.h>

#include "shell-keyboard.h"
#include "shell-action-modes.h"
#include "shell-ease.h"
#include "shell-edge-drag-gesture.h"
#include "shell-global.h"
#include "shell-input-sources.h"
#include "shell-layout-manager.h"
#include "shell-page-indicators.h"
#include "shell-popup-menu.h"
#include "shell-swipe-tracker.h"
#include "shell-util.h"

#define KEYBOARD_ANIMATION_TIME 150
#define KEYBOARD_REST_TIME (KEYBOARD_ANIMATION_TIME * 2)

#define A11Y_APPLICATIONS_SCHEMA "org.gnome.desktop.a11y.applications"
#define SHOW_KEYBOARD "screen-keyboard-enabled"
#define EMOJI_PAGE_SEPARATION 32

/* KeyContainer puts keys in a grid where a 1:1 key takes this size */
#define KEY_SIZE 2

#define KEY_RELEASE_TIMEOUT 50
#define BACKSPACE_WORD_DELETE_THRESHOLD 50

#define HIDE_PANEL_TIME 50

#define OSK_LAYOUTS_PATH "/org/gnome/shell/osk-layouts/"

/* Marks the buttons in a key's popup of variants */
#define EXTENDED_KEY_DATA "shell-osk-extended-key"

static ShellKeyboardManager *the_keyboard_manager;

static ShellInputMethod *
get_input_method (void)
{
  ClutterContext *context = clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
  ClutterInputMethod *im =
    clutter_backend_get_input_method (clutter_context_get_backend (context));

  return SHELL_IS_INPUT_METHOD (im) ? SHELL_INPUT_METHOD (im) : NULL;
}

static ClutterSeat *
get_seat (void)
{
  ClutterContext *context = clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));

  return clutter_backend_get_default_seat (clutter_context_get_backend (context));
}

static gboolean keyboard_manager_is_visible (void);

/* Input method */

struct _ShellInputMethod
{
  ClutterInputMethod parent_instance;

  IBusBus *ibus;
  IBusInputContext *context;
  GCancellable *cancellable;

  guint hints;
  guint purpose;
  ClutterInputFocus *current_focus;

  char *preedit_str;
  guint preedit_pos;
  guint preedit_anchor;
  gboolean preedit_visible;
  ClutterPreeditResetMode preedit_mode;
  GArray *preedit_hints;

  guint hide_panel_id;

  char *surrounding_text;
  guint surrounding_cursor;
  guint surrounding_anchor;

  gboolean have_cursor_rect;
  graphene_rect_t cursor_rect;

  gulong keyboard_visibility_id;
};

enum
{
  IM_SURROUNDING_TEXT_SET,
  IM_N_SIGNALS
};

static guint im_signals[IM_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellInputMethod, shell_input_method, CLUTTER_TYPE_INPUT_METHOD)

static void
im_update_capabilities (ShellInputMethod *self)
{
  guint caps = IBUS_CAP_PREEDIT_TEXT | IBUS_CAP_FOCUS;

  if (self->surrounding_text)
    caps |= IBUS_CAP_SURROUNDING_TEXT;

  if (keyboard_manager_is_visible ())
    caps |= IBUS_CAP_OSK;

  if (self->context)
    ibus_input_context_set_capabilities (self->context, caps);
}

static void
im_set_preedit (ShellInputMethod *self,
                const char       *text,
                gboolean          with_hints)
{
  ClutterInputMethod *im = CLUTTER_INPUT_METHOD (self);

  if (with_hints)
    clutter_input_method_set_preedit_text_with_attrs (im, text,
                                                      self->preedit_pos,
                                                      self->preedit_anchor,
                                                      self->preedit_mode,
                                                      (ClutterPreeditAttribute *) self->preedit_hints->data,
                                                      self->preedit_hints->len);
  else
    clutter_input_method_set_preedit_text (im, text,
                                           self->preedit_pos,
                                           self->preedit_anchor,
                                           self->preedit_mode);
}

static void
im_clear (ShellInputMethod *self)
{
  if (the_keyboard_manager)
    g_clear_signal_handler (&self->keyboard_visibility_id, the_keyboard_manager);

  if (self->cancellable)
    {
      g_cancellable_cancel (self->cancellable);
      g_clear_object (&self->cancellable);
    }

  if (self->context)
    g_signal_handlers_disconnect_by_data (self->context, self);
  g_clear_object (&self->context);

  self->hints = 0;
  self->purpose = 0;
  g_clear_pointer (&self->preedit_str, g_free);
  self->preedit_pos = 0;
  self->preedit_anchor = 0;
  self->preedit_visible = FALSE;
}

static void
im_emit_request_surrounding (ShellInputMethod *self)
{
  if (ibus_input_context_needs_surrounding_text (self->context))
    g_signal_emit_by_name (self, "request-surrounding");
}

static void
on_commit_text (IBusInputContext *context,
                IBusText         *text,
                ShellInputMethod *self)
{
  clutter_input_method_commit (CLUTTER_INPUT_METHOD (self), ibus_text_get_text (text));
}

static void
on_require_surrounding_text (IBusInputContext *context,
                             ShellInputMethod *self)
{
  clutter_input_method_request_surrounding (CLUTTER_INPUT_METHOD (self));
}

static void
on_delete_surrounding_text (IBusInputContext *context,
                            int               offset,
                            guint             nchars,
                            ShellInputMethod *self)
{
  if (!self->surrounding_text)
    {
      g_message ("On-screen keyboard: input-method engines should not call the delete-surrounding-text "
                 "API in case the input context has no SURROUNDING_TEXT capability.");
      return;
    }

  clutter_input_method_delete_surrounding (CLUTTER_INPUT_METHOD (self), offset, nchars);
}

static void
translate_preedit_attributes (ShellInputMethod *self,
                              IBusText         *text)
{
  IBusAttrList *attrs = ibus_text_get_attributes (text);
  IBusAttribute *attr;

  g_array_set_size (self->preedit_hints, 0);
  if (!attrs)
    return;

  for (guint i = 0; (attr = ibus_attr_list_get (attrs, i)) != NULL; i++)
    {
      ClutterPreeditAttribute hint;

      /* Ignore all explicit style attributes */
      if (ibus_attribute_get_attr_type (attr) != IBUS_ATTR_TYPE_HINT)
        continue;

      switch (ibus_attribute_get_value (attr))
        {
        case IBUS_ATTR_PREEDIT_DEFAULT:
          hint.hint = CLUTTER_PREEDIT_STYLE_NONE;
          break;
        case IBUS_ATTR_PREEDIT_WHOLE:
          hint.hint = CLUTTER_PREEDIT_STYLE_WHOLE;
          break;
        case IBUS_ATTR_PREEDIT_SELECTION:
          hint.hint = CLUTTER_PREEDIT_STYLE_SELECTION;
          break;
        case IBUS_ATTR_PREEDIT_PREDICTION:
          hint.hint = CLUTTER_PREEDIT_STYLE_PREDICTION;
          break;
        case IBUS_ATTR_PREEDIT_PREFIX:
          hint.hint = CLUTTER_PREEDIT_STYLE_PREFIX;
          break;
        case IBUS_ATTR_PREEDIT_SUFFIX:
          hint.hint = CLUTTER_PREEDIT_STYLE_SUFFIX;
          break;
        case IBUS_ATTR_PREEDIT_ERROR_SPELLING:
          hint.hint = CLUTTER_PREEDIT_STYLE_SPELLING_ERROR;
          break;
        case IBUS_ATTR_PREEDIT_ERROR_COMPOSE:
          hint.hint = CLUTTER_PREEDIT_STYLE_COMPOSE_ERROR;
          break;
        default:
          continue;
        }

      hint.start = ibus_attribute_get_start_index (attr);
      hint.end = ibus_attribute_get_end_index (attr);
      g_array_append_val (self->preedit_hints, hint);
    }
}

static void
on_update_preedit_text (IBusInputContext *context,
                        IBusText         *text,
                        guint             pos,
                        gboolean          visible,
                        guint             mode,
                        ShellInputMethod *self)
{
  const char *preedit;

  if (!text)
    return;

  preedit = ibus_text_get_text (text);
  if (preedit && *preedit == '\0')
    preedit = NULL;

  translate_preedit_attributes (self, text);
  self->preedit_pos = pos;
  self->preedit_anchor = pos;
  self->preedit_mode = mode;

  if (visible)
    im_set_preedit (self, preedit, TRUE);
  else if (self->preedit_visible)
    im_set_preedit (self, NULL, FALSE);

  g_free (self->preedit_str);
  self->preedit_str = g_strdup (preedit);
  self->preedit_visible = visible;
}

static void
on_show_preedit_text (IBusInputContext *context,
                      ShellInputMethod *self)
{
  self->preedit_visible = TRUE;
  im_set_preedit (self, self->preedit_str, TRUE);
}

static void
on_hide_preedit_text (IBusInputContext *context,
                      ShellInputMethod *self)
{
  im_set_preedit (self, NULL, FALSE);
  self->preedit_visible = FALSE;
}

static void
on_forward_key_event (IBusInputContext *context,
                      guint             keyval,
                      guint             keycode,
                      guint             state,
                      ShellInputMethod *self)
{
  gboolean press = (state & IBUS_RELEASE_MASK) == 0;
  const ClutterEvent *event = clutter_get_current_event ();
  guint32 time;

  state &= ~IBUS_RELEASE_MASK;

  if (event)
    time = clutter_event_get_time (event);
  else
    time = meta_display_get_current_time_roundtrip (shell_global_get_display (shell_global_get ()));

  clutter_input_method_forward_key (CLUTTER_INPUT_METHOD (self), keyval, keycode + 8,
                                    state & CLUTTER_MODIFIER_MASK, time, press);
}

static void
on_context_destroy (IBusInputContext *context,
                    ShellInputMethod *self)
{
  im_clear (self);
}

static void
on_keyboard_visibility_changed (ShellKeyboardManager *manager,
                                ShellInputMethod     *self)
{
  im_update_capabilities (self);
}

static void
on_input_context_created (GObject      *source,
                          GAsyncResult *result,
                          gpointer      user_data)
{
  ShellInputMethod *self = user_data;
  g_autoptr (GError) error = NULL;
  IBusInputContext *context;

  context = ibus_bus_create_input_context_async_finish (IBUS_BUS (source), result, &error);
  if (!context)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          g_warning ("On-screen keyboard: could not create the IBus input context: %s", error->message);
          im_clear (self);
        }
      return;
    }

  self->context = context;
  ibus_input_context_set_client_commit_preedit (context, TRUE);
  ibus_input_context_set_preedit_format (context, IBUS_PREEDIT_FORMAT_HINT);
  g_signal_connect (context, "commit-text", G_CALLBACK (on_commit_text), self);
  g_signal_connect (context, "delete-surrounding-text",
                    G_CALLBACK (on_delete_surrounding_text), self);
  g_signal_connect (context, "update-preedit-text-with-mode",
                    G_CALLBACK (on_update_preedit_text), self);
  g_signal_connect (context, "show-preedit-text", G_CALLBACK (on_show_preedit_text), self);
  g_signal_connect (context, "hide-preedit-text", G_CALLBACK (on_hide_preedit_text), self);
  g_signal_connect (context, "forward-key-event", G_CALLBACK (on_forward_key_event), self);
  g_signal_connect (context, "destroy", G_CALLBACK (on_context_destroy), self);

  if (g_signal_lookup ("require-surrounding-text", IBUS_TYPE_INPUT_CONTEXT))
    g_signal_connect (context, "require-surrounding-text",
                      G_CALLBACK (on_require_surrounding_text), self);

  self->keyboard_visibility_id =
    g_signal_connect (shell_keyboard_manager_get_default (), "visibility-changed",
                      G_CALLBACK (on_keyboard_visibility_changed), self);

  im_update_capabilities (self);
}

static void
on_ibus_connected (IBusBus          *bus,
                   ShellInputMethod *self)
{
  self->cancellable = g_cancellable_new ();
  ibus_bus_create_input_context_async (self->ibus, "gnome-shell", -1,
                                       self->cancellable,
                                       on_input_context_created, self);
}

static void
on_ibus_disconnected (IBusBus          *bus,
                      ShellInputMethod *self)
{
  im_clear (self);
}

static void
im_full_reset (ShellInputMethod *self)
{
  ibus_input_context_set_content_type (self->context, 0, 0);
  ibus_input_context_set_cursor_location (self->context, 0, 0, 0, 0);
  ibus_input_context_reset (self->context);
}

static void
im_update (ShellInputMethod *self)
{
  if (!self->context)
    return;

  im_update_capabilities (self);
  ibus_input_context_set_content_type (self->context, self->purpose, self->hints);
  if (self->have_cursor_rect)
    ibus_input_context_set_cursor_location (self->context,
                                            (int) self->cursor_rect.origin.x,
                                            (int) self->cursor_rect.origin.y,
                                            (int) self->cursor_rect.size.width,
                                            (int) self->cursor_rect.size.height);
  im_emit_request_surrounding (self);
}

static void
shell_input_method_focus_in (ClutterInputMethod *im,
                             ClutterInputFocus  *focus)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);

  g_set_object (&self->current_focus, focus);
  if (self->context)
    {
      im_update (self);
      ibus_input_context_focus_in (self->context);
      im_emit_request_surrounding (self);
    }

  g_clear_handle_id (&self->hide_panel_id, g_source_remove);
}

static void
hide_panel (gpointer user_data)
{
  ShellInputMethod *self = user_data;

  self->hide_panel_id = 0;
  clutter_input_method_set_input_panel_state (CLUTTER_INPUT_METHOD (self),
                                              CLUTTER_INPUT_PANEL_STATE_OFF);
}

static void
shell_input_method_focus_out (ClutterInputMethod *im)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);

  g_clear_object (&self->current_focus);
  if (self->context)
    {
      im_full_reset (self);
      ibus_input_context_focus_out (self->context);
    }

  if (self->preedit_str && self->preedit_visible)
    {
      /* Unset any preedit text */
      clutter_input_method_set_preedit_text (im, NULL, 0, 0, self->preedit_mode);
      g_clear_pointer (&self->preedit_str, g_free);
    }

  g_clear_handle_id (&self->hide_panel_id, g_source_remove);
  self->hide_panel_id = g_timeout_add_once (HIDE_PANEL_TIME, hide_panel, self);
  g_source_set_name_by_id (self->hide_panel_id, "[nitronic-shell] keyboard hide panel");
}

static void
shell_input_method_reset (ClutterInputMethod *im)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);

  if (self->context)
    {
      ibus_input_context_reset (self->context);
      im_emit_request_surrounding (self);
    }

  g_clear_pointer (&self->surrounding_text, g_free);
  self->surrounding_cursor = 0;
  self->surrounding_anchor = 0;
  g_clear_pointer (&self->preedit_str, g_free);
}

static void
shell_input_method_set_cursor_location (ClutterInputMethod    *im,
                                        const graphene_rect_t *rect)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);

  if (!self->context)
    return;

  self->cursor_rect = *rect;
  self->have_cursor_rect = TRUE;
  ibus_input_context_set_cursor_location (self->context,
                                          (int) rect->origin.x, (int) rect->origin.y,
                                          (int) rect->size.width, (int) rect->size.height);
  im_emit_request_surrounding (self);
}

static void
shell_input_method_set_surrounding (ClutterInputMethod *im,
                                    const char         *text,
                                    guint               cursor,
                                    guint               anchor)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);
  gboolean update_capabilities = (self->surrounding_text != NULL) != (text != NULL);
  IBusText *ibus_text;

  g_free (self->surrounding_text);
  self->surrounding_text = g_strdup (text);
  self->surrounding_cursor = cursor;
  self->surrounding_anchor = anchor;
  g_signal_emit (self, im_signals[IM_SURROUNDING_TEXT_SET], 0);

  if (!self->context || !text)
    return;

  if (update_capabilities)
    im_update_capabilities (self);

  /* Set the text after the capabilities */
  ibus_text = ibus_text_new_from_string (text);
  ibus_input_context_set_surrounding_text (self->context, ibus_text, cursor, anchor);
}

static void
shell_input_method_update_content_hints (ClutterInputMethod           *im,
                                         ClutterInputContentHintFlags  hints)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);
  guint ibus_hints = 0;

  if (hints & CLUTTER_INPUT_CONTENT_HINT_COMPLETION)
    ibus_hints |= IBUS_INPUT_HINT_WORD_COMPLETION;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_SPELLCHECK)
    ibus_hints |= IBUS_INPUT_HINT_SPELLCHECK;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_AUTO_CAPITALIZATION)
    ibus_hints |= IBUS_INPUT_HINT_UPPERCASE_SENTENCES;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_LOWERCASE)
    ibus_hints |= IBUS_INPUT_HINT_LOWERCASE;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_UPPERCASE)
    ibus_hints |= IBUS_INPUT_HINT_UPPERCASE_CHARS;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_TITLECASE)
    ibus_hints |= IBUS_INPUT_HINT_UPPERCASE_WORDS;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_SENSITIVE_DATA)
    ibus_hints |= IBUS_INPUT_HINT_PRIVATE;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_HIDDEN_TEXT)
    ibus_hints |= IBUS_INPUT_HINT_HIDDEN_TEXT;
  if (hints & CLUTTER_INPUT_CONTENT_HINT_NO_EMOJI)
    ibus_hints |= IBUS_INPUT_HINT_NO_EMOJI;

  self->hints = ibus_hints;
  if (self->context)
    ibus_input_context_set_content_type (self->context, self->purpose, self->hints);
}

static void
shell_input_method_update_content_purpose (ClutterInputMethod         *im,
                                           ClutterInputContentPurpose  purpose)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);
  guint ibus_purpose = 0;

  switch (purpose)
    {
    case CLUTTER_INPUT_CONTENT_PURPOSE_NORMAL:
      ibus_purpose = IBUS_INPUT_PURPOSE_FREE_FORM;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_ALPHA:
      ibus_purpose = IBUS_INPUT_PURPOSE_ALPHA;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_DIGITS:
      ibus_purpose = IBUS_INPUT_PURPOSE_DIGITS;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_NUMBER:
      ibus_purpose = IBUS_INPUT_PURPOSE_NUMBER;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_PHONE:
      ibus_purpose = IBUS_INPUT_PURPOSE_PHONE;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_URL:
      ibus_purpose = IBUS_INPUT_PURPOSE_URL;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_EMAIL:
      ibus_purpose = IBUS_INPUT_PURPOSE_EMAIL;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_NAME:
      ibus_purpose = IBUS_INPUT_PURPOSE_NAME;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_PASSWORD:
      ibus_purpose = IBUS_INPUT_PURPOSE_PASSWORD;
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_TERMINAL:
      ibus_purpose = IBUS_INPUT_PURPOSE_TERMINAL;
      break;
    default:
      break;
    }

  self->purpose = ibus_purpose;
  if (self->context)
    ibus_input_context_set_content_type (self->context, self->purpose, self->hints);
}

typedef struct
{
  ShellInputMethod *self;
  IBusInputContext *context;
  ClutterEvent *event;
} KeyEventData;

static void
on_key_event_processed (GObject      *source,
                        GAsyncResult *result,
                        gpointer      user_data)
{
  KeyEventData *data = user_data;
  g_autoptr (GError) error = NULL;
  gboolean retval;

  retval = ibus_input_context_process_key_event_async_finish (IBUS_INPUT_CONTEXT (source),
                                                              result, &error);
  if (error)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_message ("On-screen keyboard: error processing key on IM: %s", error->message);
    }
  else if (data->context == data->self->context)
    {
      clutter_input_method_notify_key_event (CLUTTER_INPUT_METHOD (data->self),
                                             data->event, retval);
    }

  g_object_unref (data->self);
  g_object_unref (data->context);
  clutter_event_free (data->event);
  g_free (data);
}

static gboolean
shell_input_method_filter_key_event (ClutterInputMethod *im,
                                     const ClutterEvent *event)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (im);
  ShellInputSourceManager *sources = shell_input_source_manager_get_default ();
  KeyEventData *data;
  guint state;

  if (!self->context)
    return FALSE;
  if (!shell_input_source_manager_get_current_source (sources))
    return FALSE;

  state = clutter_event_get_state (event);
  if (state & IBUS_IGNORED_MASK)
    return FALSE;

  if (clutter_event_type (event) == CLUTTER_KEY_RELEASE)
    state |= IBUS_RELEASE_MASK;

  data = g_new0 (KeyEventData, 1);
  data->self = g_object_ref (self);
  data->context = g_object_ref (self->context);
  data->event = clutter_event_copy (event);

  ibus_input_context_process_key_event_async (self->context,
                                              clutter_event_get_key_symbol (event),
                                              /* XKB keycodes to evcodes */
                                              clutter_event_get_key_code (event) - 8,
                                              state, -1, self->cancellable,
                                              on_key_event_processed, data);
  return TRUE;
}

/* Feeds a key from the on-screen keyboard to the input method. The
 * callback gets whether it was handled. */
typedef void (*VirtualKeyDone) (gboolean handled, gpointer user_data);

typedef struct
{
  IBusInputContext *context;
  guint keyval;
  gboolean released;
  VirtualKeyDone done;
  gpointer user_data;
} VirtualKeyData;

static void
on_virtual_key_processed (GObject      *source,
                          GAsyncResult *result,
                          gpointer      user_data)
{
  VirtualKeyData *data = user_data;
  g_autoptr (GError) error = NULL;
  gboolean handled;

  handled = ibus_input_context_process_key_event_async_finish (IBUS_INPUT_CONTEXT (source),
                                                               result, &error);
  if (!error && handled && !data->released)
    {
      data->released = TRUE;
      ibus_input_context_process_key_event_async (data->context, data->keyval, 0,
                                                  IBUS_RELEASE_MASK, -1, NULL,
                                                  on_virtual_key_processed, data);
      return;
    }

  data->done (!error && data->released, data->user_data);
  g_object_unref (data->context);
  g_free (data);
}

static void
im_handle_virtual_key (ShellInputMethod *self,
                       guint             keyval,
                       VirtualKeyDone    done,
                       gpointer          user_data)
{
  VirtualKeyData *data;

  if (!self->context)
    {
      done (FALSE, user_data);
      return;
    }

  data = g_new0 (VirtualKeyData, 1);
  data->context = g_object_ref (self->context);
  data->keyval = keyval;
  data->done = done;
  data->user_data = user_data;
  ibus_input_context_process_key_event_async (self->context, keyval, 0, 0, -1, NULL,
                                              on_virtual_key_processed, data);
}

/**
 * shell_input_method_new:
 *
 * Returns: (transfer full): a new #ShellInputMethod
 */
ShellInputMethod *
shell_input_method_new (void)
{
  return g_object_new (SHELL_TYPE_INPUT_METHOD, NULL);
}

/**
 * shell_input_method_get_surrounding_text:
 * @self: a #ShellInputMethod
 * @cursor: (out) (optional): the cursor position
 * @anchor: (out) (optional): the selection anchor
 *
 * Returns: (nullable): the text around the cursor, if the client gave it
 */
const char *
shell_input_method_get_surrounding_text (ShellInputMethod *self,
                                         guint            *cursor,
                                         guint            *anchor)
{
  g_return_val_if_fail (SHELL_IS_INPUT_METHOD (self), NULL);

  if (cursor)
    *cursor = self->surrounding_cursor;
  if (anchor)
    *anchor = self->surrounding_anchor;

  return self->surrounding_text;
}

/**
 * shell_input_method_has_preedit:
 * @self: a #ShellInputMethod
 *
 * Returns: whether there is visible pre-edit text
 */
gboolean
shell_input_method_has_preedit (ShellInputMethod *self)
{
  g_return_val_if_fail (SHELL_IS_INPUT_METHOD (self), FALSE);

  return self->preedit_visible && self->preedit_str && *self->preedit_str;
}

static void
on_can_show_preedit_changed (ShellInputMethod *self)
{
  im_update_capabilities (self);
}

static void
shell_input_method_finalize (GObject *object)
{
  ShellInputMethod *self = SHELL_INPUT_METHOD (object);

  im_clear (self);
  g_clear_handle_id (&self->hide_panel_id, g_source_remove);
  if (self->ibus)
    g_signal_handlers_disconnect_by_data (self->ibus, self);
  g_clear_object (&self->ibus);
  g_clear_object (&self->current_focus);
  g_clear_pointer (&self->surrounding_text, g_free);
  g_array_unref (self->preedit_hints);

  G_OBJECT_CLASS (shell_input_method_parent_class)->finalize (object);
}

static void
shell_input_method_class_init (ShellInputMethodClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterInputMethodClass *im_class = CLUTTER_INPUT_METHOD_CLASS (klass);

  object_class->finalize = shell_input_method_finalize;

  im_class->focus_in = shell_input_method_focus_in;
  im_class->focus_out = shell_input_method_focus_out;
  im_class->reset = shell_input_method_reset;
  im_class->set_cursor_location = shell_input_method_set_cursor_location;
  im_class->set_surrounding = shell_input_method_set_surrounding;
  im_class->update_content_hints = shell_input_method_update_content_hints;
  im_class->update_content_purpose = shell_input_method_update_content_purpose;
  im_class->filter_key_event = shell_input_method_filter_key_event;

  im_signals[IM_SURROUNDING_TEXT_SET] =
    g_signal_new ("surrounding-text-set", G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_input_method_init (ShellInputMethod *self)
{
  self->preedit_hints = g_array_new (FALSE, FALSE, sizeof (ClutterPreeditAttribute));

  self->ibus = ibus_bus_new_async ();
  g_signal_connect (self->ibus, "connected", G_CALLBACK (on_ibus_connected), self);
  g_signal_connect (self->ibus, "disconnected", G_CALLBACK (on_ibus_disconnected), self);
  g_signal_connect (self, "notify::can-show-preedit",
                    G_CALLBACK (on_can_show_preedit_changed), NULL);

  if (ibus_bus_is_connected (self->ibus))
    on_ibus_connected (self->ibus, self);
}

/* AspectContainer: keeps the aspect ratio of its contents */

#define OSK_TYPE_ASPECT_CONTAINER (osk_aspect_container_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskAspectContainer, osk_aspect_container, OSK, ASPECT_CONTAINER, StWidget)

struct _ShellOskAspectContainer
{
  StWidget parent_instance;
  float ratio;
};

G_DEFINE_FINAL_TYPE (ShellOskAspectContainer, osk_aspect_container, ST_TYPE_WIDGET)

static void
osk_aspect_container_set_ratio (ShellOskAspectContainer *self,
                                float                   rel_width,
                                float                   rel_height)
{
  if (rel_height <= 0)
    return;

  self->ratio = rel_width / rel_height;
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
osk_aspect_container_get_preferred_width (ClutterActor *actor,
                                          float         for_height,
                                          float        *min,
                                          float        *nat)
{
  ShellOskAspectContainer *self = OSK_ASPECT_CONTAINER (actor);

  CLUTTER_ACTOR_CLASS (osk_aspect_container_parent_class)->get_preferred_width (actor, for_height,
                                                                               min, nat);
  if (for_height > 0 && nat)
    *nat = for_height * self->ratio;
}

static void
osk_aspect_container_get_preferred_height (ClutterActor *actor,
                                           float         for_width,
                                           float        *min,
                                           float        *nat)
{
  ShellOskAspectContainer *self = OSK_ASPECT_CONTAINER (actor);

  CLUTTER_ACTOR_CLASS (osk_aspect_container_parent_class)->get_preferred_height (actor, for_width,
                                                                                min, nat);
  if (for_width > 0 && nat)
    *nat = for_width / self->ratio;
}

static void
osk_aspect_container_allocate (ClutterActor          *actor,
                               const ClutterActorBox *box)
{
  ShellOskAspectContainer *self = OSK_ASPECT_CONTAINER (actor);
  ClutterActorBox b = *box;
  float width = clutter_actor_box_get_width (&b);
  float height = clutter_actor_box_get_height (&b);

  if (width > 0 && height > 0 && width / height >= self->ratio)
    {
      /* Restrict horizontally */
      float diff = width - height * self->ratio;

      b.x1 += floorf (diff / 2);
      b.x2 -= ceilf (diff / 2);
    }

  CLUTTER_ACTOR_CLASS (osk_aspect_container_parent_class)->allocate (actor, &b);
}

static void
osk_aspect_container_class_init (ShellOskAspectContainerClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->get_preferred_width = osk_aspect_container_get_preferred_width;
  actor_class->get_preferred_height = osk_aspect_container_get_preferred_height;
  actor_class->allocate = osk_aspect_container_allocate;
}

static void
osk_aspect_container_init (ShellOskAspectContainer *self)
{
  self->ratio = 1;
}

static ClutterActor *
aspect_container_new (gboolean x_expand)
{
  return g_object_new (OSK_TYPE_ASPECT_CONTAINER,
                       "layout-manager", clutter_bin_layout_new (),
                       "x-expand", x_expand,
                       "y-expand", TRUE,
                       NULL);
}

/* A popup that doesn't grab, so typing goes on while it is open */

#define OSK_TYPE_POPUP (osk_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskPopup, osk_popup, OSK, POPUP, ShellPopupMenu)

struct _ShellOskPopup
{
  ShellPopupMenu parent_instance;
  ClutterAction *click_gesture;
};

G_DEFINE_FINAL_TYPE (ShellOskPopup, osk_popup, SHELL_TYPE_POPUP_MENU)

static void
close_popup_full (ShellOskPopup *self)
{
  shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self), SHELL_POPUP_ANIMATION_FULL);
}

static void
on_popup_source_mapped (ClutterActor  *actor,
                        GParamSpec    *pspec,
                        ShellOskPopup *self)
{
  if (!clutter_actor_is_mapped (actor))
    close_popup_full (self);
}

static gboolean
on_popup_click_may_recognize (ClutterGesture *gesture,
                              ShellOskPopup  *self)
{
  ClutterActor *menu = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self));
  graphene_point_t coords;
  ClutterActor *target;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (gesture), &coords);
  target = clutter_stage_get_actor_at_pos (shell_global_get_stage (shell_global_get ()), CLUTTER_PICK_ALL,
                                           coords.x, coords.y);

  return target != menu && !clutter_actor_contains (menu, target);
}

static void
popup_remove_gesture (ShellOskPopup *self)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

  if (clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self->click_gesture)) == stage)
    clutter_actor_remove_action (stage, self->click_gesture);
}

static gboolean
osk_popup_open (ShellPopupMenuBase  *menu,
                ShellPopupAnimation  animation)
{
  ShellOskPopup *self = OSK_POPUP (menu);

  if (!SHELL_POPUP_MENU_BASE_CLASS (osk_popup_parent_class)->open (menu, animation))
    return FALSE;

  popup_remove_gesture (self);
  clutter_actor_add_action_full (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())), "close-popup-gesture",
                                 CLUTTER_PHASE_CAPTURE, self->click_gesture);
  return TRUE;
}

static gboolean
osk_popup_close (ShellPopupMenuBase  *menu,
                 ShellPopupAnimation  animation)
{
  if (!SHELL_POPUP_MENU_BASE_CLASS (osk_popup_parent_class)->close (menu, animation))
    return FALSE;

  popup_remove_gesture (OSK_POPUP (menu));
  return TRUE;
}

static void
osk_popup_destroy (ShellPopupMenuBase *menu)
{
  ShellOskPopup *self = OSK_POPUP (menu);
  ClutterActor *source = shell_popup_menu_base_get_source_actor (menu);

  popup_remove_gesture (self);
  if (source)
    g_signal_handlers_disconnect_by_data (source, self);

  SHELL_POPUP_MENU_BASE_CLASS (osk_popup_parent_class)->destroy (menu);
}

static void
osk_popup_finalize (GObject *object)
{
  ShellOskPopup *self = OSK_POPUP (object);

  g_clear_object (&self->click_gesture);

  G_OBJECT_CLASS (osk_popup_parent_class)->finalize (object);
}

static void
osk_popup_class_init (ShellOskPopupClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *menu_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->finalize = osk_popup_finalize;
  menu_class->open = osk_popup_open;
  menu_class->close = osk_popup_close;
  menu_class->destroy = osk_popup_destroy;
}

static void
osk_popup_init (ShellOskPopup *self)
{
  self->click_gesture = g_object_ref_sink (clutter_click_gesture_new ());
  g_signal_connect (self->click_gesture, "may-recognize",
                    G_CALLBACK (on_popup_click_may_recognize), self);
  g_signal_connect_swapped (self->click_gesture, "recognize",
                            G_CALLBACK (close_popup_full), self);
}

static ShellPopupMenuBase *
osk_popup_new (ClutterActor *source,
               StSide        arrow_side)
{
  ShellOskPopup *self = g_object_new (OSK_TYPE_POPUP,
                                 "source-actor", source,
                                 "arrow-alignment", 0.5f,
                                 "arrow-side", arrow_side,
                                 NULL);

  g_signal_connect_object (source, "destroy",
                           G_CALLBACK (close_popup_full), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (source, "notify::mapped",
                           G_CALLBACK (on_popup_source_mapped), self, 0);

  return SHELL_POPUP_MENU_BASE (self);
}

static void
popup_menu_free (ShellPopupMenuBase **menu)
{
  if (*menu)
    {
      shell_popup_menu_base_destroy (*menu);
      g_clear_object (menu);
    }
}

/* Keys */

#define OSK_TYPE_KEY (osk_key_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskKey, osk_key, OSK, KEY, StBoxLayout)

struct _ShellOskKey
{
  StBoxLayout parent_instance;

  guint keyval;
  ClutterActor *key_button;
  StIcon *icon;
  char **extended_keys;
  ShellPopupMenuBase *menu;
  gboolean has_action;
};

enum
{
  KEY_LONG_PRESS,
  KEY_RELEASED,
  KEY_KEYVAL,
  KEY_COMMIT,
  KEY_N_SIGNALS
};

static guint key_signals[KEY_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellOskKey, osk_key, ST_TYPE_BOX_LAYOUT)

static ClutterActor *osk_key_make_button (ShellOskKey     *self,
                                          const char *commit_string,
                                          const char *label,
                                          const char *icon_name);

static void
osk_key_ensure_extended_keys_popup (ShellOskKey *self)
{
  ClutterActor *box;
  float width, height;

  if (!self->extended_keys || !self->extended_keys[0] || self->menu)
    return;

  self->menu = osk_popup_new (self->key_button, ST_SIDE_BOTTOM);
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_actor (self->menu)),
                                  "keyboard-subkeys-boxpointer");
  box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (self->menu));
  st_box_layout_set_orientation (ST_BOX_LAYOUT (box), CLUTTER_ORIENTATION_HORIZONTAL);
  st_widget_set_style_class_name (ST_WIDGET (box), "key-container");

  {
    ClutterActorBox alloc;

    clutter_actor_get_allocation_box (self->key_button, &alloc);
    clutter_actor_box_get_size (&alloc, &width, &height);
  }

  for (int i = 0; self->extended_keys[i]; i++)
    {
      ClutterActor *key = osk_key_make_button (self, self->extended_keys[i], NULL, NULL);

      g_object_set_data (G_OBJECT (key), EXTENDED_KEY_DATA, GINT_TO_POINTER (TRUE));
      clutter_actor_add_child (box, key);
      clutter_actor_set_size (key, width, height);
    }

  g_object_set_data (G_OBJECT (self->key_button), EXTENDED_KEY_DATA, GINT_TO_POINTER (TRUE));
  shell_layout_manager_add_top_chrome (shell_layout_manager_get_default (),
                                       shell_popup_menu_base_get_actor (self->menu),
                                       SHELL_CHROME_NONE);
}

static void
on_key_long_press (ClutterGesture *gesture,
                   ShellOskKey    *self)
{
  g_signal_emit (self, key_signals[KEY_LONG_PRESS], 0);
  if (self->extended_keys && self->extended_keys[0])
    {
      osk_key_ensure_extended_keys_popup (self);
      shell_popup_menu_base_open (self->menu, SHELL_POPUP_ANIMATION_FULL);
    }
}

static void
on_key_clicked (StButton    *button,
                int         clicked_button,
                ShellOskKey *self)
{
  const char *commit = g_object_get_data (G_OBJECT (button), "shell-osk-commit");

  if (self->keyval && CLUTTER_ACTOR (button) == self->key_button)
    g_signal_emit (self, key_signals[KEY_KEYVAL], 0, self->keyval);
  else if (commit)
    g_signal_emit (self, key_signals[KEY_COMMIT], 0, commit);
  else if (!self->has_action)
    g_warning ("On-screen keyboard: a key needs a keyval, commit string or action");

  g_signal_emit (self, key_signals[KEY_RELEASED], 0);
  if (self->menu)
    shell_popup_menu_base_close (self->menu, SHELL_POPUP_ANIMATION_FULL);
}

static ClutterActor *
osk_key_make_button (ShellOskKey *self,
                     const char  *commit_string,
                     const char  *label,
                     const char  *icon_name)
{
  ClutterActor *button = g_object_new (ST_TYPE_BUTTON,
                                       "style-class", "keyboard-key",
                                       "x-expand", TRUE,
                                       NULL);
  ClutterAction *long_press;

  if (icon_name)
    {
      StIcon *icon = ST_ICON (st_icon_new ());

      st_icon_set_icon_name (icon, icon_name);
      st_bin_set_child (ST_BIN (button), CLUTTER_ACTOR (icon));
      self->icon = icon;
    }
  else if (label)
    {
      st_button_set_label (ST_BUTTON (button), label);
    }
  else if (commit_string)
    {
      st_button_set_label (ST_BUTTON (button), commit_string);
    }

  g_object_set_data_full (G_OBJECT (button), "shell-osk-commit",
                          g_strdup (commit_string), g_free);

  long_press = clutter_long_press_gesture_new ();
  g_signal_connect (long_press, "recognize", G_CALLBACK (on_key_long_press), self);
  clutter_actor_add_action (button, long_press);

  g_signal_connect (button, "clicked", G_CALLBACK (on_key_clicked), self);

  return button;
}

static ShellOskKey *
osk_key_new (const char         *commit_string,
             const char         *label,
             const char         *icon_name,
             guint               keyval,
             gboolean            has_action,
             const char * const *extended_keys)
{
  ShellOskKey *self = g_object_new (OSK_TYPE_KEY, "style-class", "key-container", NULL);

  self->keyval = keyval;
  self->has_action = has_action;
  self->extended_keys = g_strdupv ((char **) extended_keys);
  self->key_button = osk_key_make_button (self, commit_string, label, icon_name);

  /* In a container, so keys can be padded without losing the proportions
   * between them */
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->key_button);

  return self;
}

static void
osk_key_set_latched (ShellOskKey *self,
                     gboolean    latched)
{
  if (latched)
    st_widget_add_style_pseudo_class (ST_WIDGET (self->key_button), "latched");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self->key_button), "latched");
}

static void
osk_key_set_icon_name (ShellOskKey *self,
                       const char  *icon_name)
{
  if (self->icon)
    st_icon_set_icon_name (self->icon, icon_name);
}

static void
osk_key_destroy (ClutterActor *actor)
{
  ShellOskKey *self = OSK_KEY (actor);

  popup_menu_free (&self->menu);

  CLUTTER_ACTOR_CLASS (osk_key_parent_class)->destroy (actor);
}

static void
osk_key_finalize (GObject *object)
{
  ShellOskKey *self = OSK_KEY (object);

  g_strfreev (self->extended_keys);

  G_OBJECT_CLASS (osk_key_parent_class)->finalize (object);
}

static void
osk_key_class_init (ShellOskKeyClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->finalize = osk_key_finalize;
  actor_class->destroy = osk_key_destroy;

  key_signals[KEY_LONG_PRESS] =
    g_signal_new ("long-press", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  key_signals[KEY_RELEASED] =
    g_signal_new ("released", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  key_signals[KEY_KEYVAL] =
    g_signal_new ("keyval", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  key_signals[KEY_COMMIT] =
    g_signal_new ("commit", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
osk_key_init (ShellOskKey *self)
{
}

/* KeyContainer: a grid of keys */

#define OSK_TYPE_KEY_CONTAINER (osk_key_container_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskKeyContainer, osk_key_container, OSK, KEY_CONTAINER, StWidget)

struct _ShellOskKeyContainer
{
  StWidget parent_instance;

  ClutterLayoutManager *grid;
  int n_rows;
  double current_col;
  double max_cols;

  GPtrArray *shift_keys;
};

G_DEFINE_FINAL_TYPE (ShellOskKeyContainer, osk_key_container, ST_TYPE_WIDGET)

static void
osk_key_container_append_row (ShellOskKeyContainer *self)
{
  self->n_rows++;
  self->current_col = 0;
}

static void
osk_key_container_append_key (ShellOskKeyContainer *self,
                              ClutterActor         *key,
                              double               width,
                              double               height,
                              double               left_offset)
{
  double left = self->current_col + left_offset;

  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (self->grid), key,
                              (int) round (left * KEY_SIZE),
                              self->n_rows * KEY_SIZE,
                              (int) round (width * KEY_SIZE),
                              (int) round (height * KEY_SIZE));

  self->current_col += left_offset + width;
  self->max_cols = MAX (self->current_col, self->max_cols);
}

static void
osk_key_container_finalize (GObject *object)
{
  ShellOskKeyContainer *self = OSK_KEY_CONTAINER (object);

  g_ptr_array_unref (self->shift_keys);

  G_OBJECT_CLASS (osk_key_container_parent_class)->finalize (object);
}

static void
osk_key_container_class_init (ShellOskKeyContainerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = osk_key_container_finalize;
}

static void
osk_key_container_init (ShellOskKeyContainer *self)
{
  self->shift_keys = g_ptr_array_new ();
}

static ShellOskKeyContainer *
osk_key_container_new (void)
{
  ClutterLayoutManager *grid = g_object_new (CLUTTER_TYPE_GRID_LAYOUT,
                                             "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                             "column-homogeneous", TRUE,
                                             "row-homogeneous", TRUE,
                                             NULL);
  ShellOskKeyContainer *self = g_object_new (OSK_TYPE_KEY_CONTAINER,
                                        "layout-manager", grid,
                                        "x-expand", TRUE,
                                        "y-expand", TRUE,
                                        NULL);

  self->grid = grid;
  return self;
}

static ClutterLayoutManager *
homogeneous_grid_new (void)
{
  return g_object_new (CLUTTER_TYPE_GRID_LAYOUT,
                       "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                       "column-homogeneous", TRUE,
                       "row-homogeneous", TRUE,
                       NULL);
}

/* Layout data */

static JsonNode *
load_json_resource (const char *name)
{
  g_autofree char *path = g_strconcat (OSK_LAYOUTS_PATH, name, ".json", NULL);
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) error = NULL;
  gsize size;
  const char *data;

  bytes = g_resources_lookup_data (path, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
  if (!bytes)
    return NULL;

  data = g_bytes_get_data (bytes, &size);
  parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, data, size, &error))
    {
      g_warning ("On-screen keyboard: could not load layout %s: %s", name, error->message);
      return NULL;
    }

  return json_node_ref (json_parser_get_root (parser));
}

static const char *
json_get_string (JsonObject *object,
                 const char *member)
{
  JsonNode *node = json_object_get_member (object, member);

  if (!node || !JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;

  return json_node_get_string (node);
}

static double
json_get_number (JsonObject *object,
                 const char *member,
                 double      fallback)
{
  JsonNode *node = json_object_get_member (object, member);

  if (!node || !JSON_NODE_HOLDS_VALUE (node))
    return fallback;

  return json_node_get_double (node);
}

/* Emoji */

typedef struct
{
  char *label;
  char **variants;
} EmojiKey;

typedef struct
{
  const char *first;
  const char *label;
  GPtrArray *keys;
  ShellOskKey *button;
} EmojiSection;

static const struct
{
  const char *first;
  const char *label;
} emoji_sections[] = {
  { "grinning face", "🙂️" },
  { "selfie", "👍️" },
  { "monkey face", "🌷️" },
  { "grapes", "🍴️" },
  { "globe showing Europe-Africa", "✈️" },
  { "jack-o-lantern", "🏃️" },
  { "muted speaker", "🔔️" },
  { "ATM sign", "❤️" },
  { "chequered flag", "🚩️" },
};

#define N_EMOJI_SECTIONS G_N_ELEMENTS (emoji_sections)

static void
emoji_key_free (EmojiKey *key)
{
  g_free (key->label);
  g_strfreev (key->variants);
  g_free (key);
}

typedef struct
{
  GPtrArray *keys; /* borrowed from the section */
  int n_pages;
  int page;
  EmojiSection *section;
} EmojiPage;

#define OSK_TYPE_EMOJI_PAGER (osk_emoji_pager_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskEmojiPager, osk_emoji_pager, OSK, EMOJI_PAGER, StWidget)

struct _ShellOskEmojiPager
{
  StWidget parent_instance;

  EmojiSection *sections;
  GArray *pages;
  ClutterActor *panel;
  int cur_page;
  int following_page;
  ClutterActor *following_panel;
  int delta;
  float width;
  int n_cols;
  int n_rows;
  ShellSwipeTracker *swipe_tracker;
};

enum
{
  PAGER_PROP_0,
  PAGER_PROP_DELTA,
  PAGER_N_PROPS
};

static GParamSpec *pager_props[PAGER_N_PROPS];

enum
{
  PAGER_EMOJI,
  PAGER_PAGE_CHANGED,
  PAGER_N_SIGNALS
};

static guint pager_signals[PAGER_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellOskEmojiPager, osk_emoji_pager, ST_TYPE_WIDGET)

static int
pager_following_page (ShellOskEmojiPager *self)
{
  int n = (int) self->pages->len;

  if (self->delta == 0 || n == 0)
    return -1;

  if (self->delta < 0)
    return (self->cur_page + 1) % n;
  else
    return (self->cur_page + n - 1) % n;
}

static void
on_emoji_key_commit (ShellOskKey        *key,
                     const char         *str,
                     ShellOskEmojiPager *self)
{
  g_signal_emit (self, pager_signals[PAGER_EMOJI], 0, str);
}

static ClutterActor *
pager_generate_panel (ShellOskEmojiPager *self,
                      int                n_page)
{
  ClutterLayoutManager *grid = homogeneous_grid_new ();
  ClutterActor *panel = g_object_new (ST_TYPE_WIDGET,
                                      "layout-manager", grid,
                                      "style-class", "emoji-page",
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      NULL);
  EmojiPage *page = &g_array_index (self->pages, EmojiPage, n_page);
  int col = 0, row = 0;
  int items_per_page = self->n_cols * self->n_rows;

  /* An expander keeps the proportions right when the page isn't full */
  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (grid), clutter_actor_new (),
                              0, 0, self->n_cols, self->n_rows);

  for (int i = page->page * items_per_page;
       i < (int) page->keys->len && i < (page->page + 1) * items_per_page;
       i++)
    {
      EmojiKey *emoji = g_ptr_array_index (page->keys, i);
      ShellOskKey *key = osk_key_new (emoji->label, NULL, NULL, 0, FALSE,
                                 (const char * const *) emoji->variants);

      g_signal_connect (key, "commit", G_CALLBACK (on_emoji_key_commit), self);
      clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (grid), CLUTTER_ACTOR (key),
                                  col, row, 1, 1);

      if (++col >= self->n_cols)
        {
          col = 0;
          row++;
        }
    }

  return panel;
}

static void
osk_emoji_pager_set_delta (ShellOskEmojiPager *self,
                           int                value)
{
  int following;
  float multiplier;

  if (self->delta == value)
    return;

  self->delta = value;
  g_object_notify_by_pspec (G_OBJECT (self), pager_props[PAGER_PROP_DELTA]);

  following = pager_following_page (self);
  if (self->following_page != following)
    {
      g_clear_pointer (&self->following_panel, clutter_actor_destroy);

      if (following >= 0)
        {
          self->following_panel = pager_generate_panel (self, following);
          clutter_actor_add_child (CLUTTER_ACTOR (self), self->following_panel);
        }

      self->following_page = following;
    }

  multiplier = shell_util_is_rtl (CLUTTER_ACTOR (self)) ? -1 : 1;

  if (self->panel)
    clutter_actor_set_translation (self->panel, value * multiplier, 0, 0);
  if (self->following_panel)
    {
      float translation = value < 0
        ? self->width + EMOJI_PAGE_SEPARATION
        : -self->width - EMOJI_PAGE_SEPARATION;

      clutter_actor_set_translation (self->following_panel,
                                     value * multiplier + translation * multiplier, 0, 0);
    }
}

static void
osk_emoji_pager_set_current_page (ShellOskEmojiPager *self,
                                  int                n_page)
{
  EmojiPage *page;

  if (self->cur_page == n_page || n_page < 0 || n_page >= (int) self->pages->len)
    return;

  self->cur_page = n_page;
  g_clear_pointer (&self->panel, clutter_actor_destroy);

  /* Reuse the following page if possible */
  if (n_page == self->following_page)
    {
      self->panel = self->following_panel;
      self->following_panel = NULL;
    }

  g_clear_pointer (&self->following_panel, clutter_actor_destroy);
  self->following_page = -1;
  self->delta = 0;

  if (!self->panel)
    {
      self->panel = pager_generate_panel (self, n_page);
      clutter_actor_add_child (CLUTTER_ACTOR (self), self->panel);
    }
  clutter_actor_set_translation (self->panel, 0, 0, 0);

  page = &g_array_index (self->pages, EmojiPage, n_page);
  g_signal_emit (self, pager_signals[PAGER_PAGE_CHANGED], 0,
                 page->section->label, page->page, page->n_pages);
}

static void
osk_emoji_pager_set_current_section (ShellOskEmojiPager *self,
                                     EmojiSection       *section,
                                     int                n_page)
{
  for (guint i = 0; i < self->pages->len; i++)
    {
      EmojiPage *page = &g_array_index (self->pages, EmojiPage, i);

      if (page->section == section && page->page == n_page)
        {
          osk_emoji_pager_set_current_page (self, i);
          break;
        }
    }
}

static void
osk_emoji_pager_set_ratio (ShellOskEmojiPager *self,
                           int                n_cols,
                           int                n_rows)
{
  int items_per_page;

  self->n_cols = MAX (n_cols, 1);
  self->n_rows = MAX (n_rows, 1);
  items_per_page = self->n_cols * self->n_rows;

  g_array_set_size (self->pages, 0);
  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    {
      EmojiSection *section = &self->sections[i];
      int n_pages = ((int) section->keys->len + items_per_page - 1) / items_per_page;

      for (int p = 0; p < n_pages; p++)
        {
          EmojiPage page = { section->keys, n_pages, p, section };

          g_array_append_val (self->pages, page);
        }
    }
}

static void
on_pager_swipe_begin (ShellSwipeTracker  *tracker,
                      guint              monitor,
                      ShellOskEmojiPager *self)
{
  static const double points[] = { -1, 0, 1 };

  self->width = clutter_actor_get_width (CLUTTER_ACTOR (self));
  shell_swipe_tracker_confirm_swipe (tracker, self->width, points, 3, 0, 0);
}

static void
on_pager_swipe_update (ShellSwipeTracker  *tracker,
                       double             progress,
                       ShellOskEmojiPager *self)
{
  osk_emoji_pager_set_delta (self, (int) (-progress * self->width));
}

static void
on_pager_page_swiped (ClutterActor *actor,
                      gboolean      finished,
                      gpointer      user_data)
{
  ShellOskEmojiPager *self = OSK_EMOJI_PAGER (actor);

  if (finished)
    osk_emoji_pager_set_current_page (self, pager_following_page (self));
}

static void
on_pager_swipe_end (ShellSwipeTracker  *tracker,
                    guint64            duration,
                    double             end_progress,
                    ShellOskEmojiPager *self)
{
  GValue value = G_VALUE_INIT;

  clutter_actor_remove_all_transitions (CLUTTER_ACTOR (self));

  g_value_init (&value, G_TYPE_INT);
  if (end_progress == 0)
    {
      g_value_set_int (&value, 0);
      shell_ease_property (CLUTTER_ACTOR (self), "delta", &value, duration,
                           CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    }
  else
    {
      g_value_set_int (&value, (int) (end_progress < 0
                                      ? self->width + EMOJI_PAGE_SEPARATION
                                      : -self->width - EMOJI_PAGE_SEPARATION));
      shell_ease_property (CLUTTER_ACTOR (self), "delta", &value, duration,
                           CLUTTER_EASE_OUT_QUAD, on_pager_page_swiped, NULL);
    }
  g_value_unset (&value);
}

static void
on_pager_visible_changed (ShellOskEmojiPager *self)
{
  if (self->swipe_tracker)
    shell_swipe_tracker_set_enabled (self->swipe_tracker,
                                     clutter_actor_is_visible (CLUTTER_ACTOR (self)));
}

static void
osk_emoji_pager_destroy (ClutterActor *actor)
{
  ShellOskEmojiPager *self = OSK_EMOJI_PAGER (actor);

  if (self->swipe_tracker)
    {
      shell_swipe_tracker_destroy (self->swipe_tracker);
      g_clear_object (&self->swipe_tracker);
    }

  CLUTTER_ACTOR_CLASS (osk_emoji_pager_parent_class)->destroy (actor);
}

static void
osk_emoji_pager_finalize (GObject *object)
{
  ShellOskEmojiPager *self = OSK_EMOJI_PAGER (object);

  g_array_unref (self->pages);

  G_OBJECT_CLASS (osk_emoji_pager_parent_class)->finalize (object);
}

static void
osk_emoji_pager_get_property (GObject    *object,
                              guint       prop_id,
                              GValue     *value,
                              GParamSpec *pspec)
{
  switch (prop_id)
    {
    case PAGER_PROP_DELTA:
      g_value_set_int (value, OSK_EMOJI_PAGER (object)->delta);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
osk_emoji_pager_set_property (GObject      *object,
                              guint         prop_id,
                              const GValue *value,
                              GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case PAGER_PROP_DELTA:
      osk_emoji_pager_set_delta (OSK_EMOJI_PAGER (object), g_value_get_int (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
osk_emoji_pager_class_init (ShellOskEmojiPagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->finalize = osk_emoji_pager_finalize;
  object_class->get_property = osk_emoji_pager_get_property;
  object_class->set_property = osk_emoji_pager_set_property;
  actor_class->destroy = osk_emoji_pager_destroy;

  pager_props[PAGER_PROP_DELTA] =
    g_param_spec_int ("delta", NULL, NULL, G_MININT32, G_MAXINT32, 0,
                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                      G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, PAGER_N_PROPS, pager_props);

  pager_signals[PAGER_EMOJI] =
    g_signal_new ("emoji", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
  pager_signals[PAGER_PAGE_CHANGED] =
    g_signal_new ("page-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 3,
                  G_TYPE_STRING, G_TYPE_INT, G_TYPE_INT);
}

static void
osk_emoji_pager_init (ShellOskEmojiPager *self)
{
  self->pages = g_array_new (FALSE, FALSE, sizeof (EmojiPage));
  self->cur_page = -1;
  self->following_page = -1;
}

static ShellOskEmojiPager *
osk_emoji_pager_new (EmojiSection *sections)
{
  ShellOskEmojiPager *self = g_object_new (OSK_TYPE_EMOJI_PAGER,
                                      "layout-manager", clutter_bin_layout_new (),
                                      "reactive", TRUE,
                                      "clip-to-allocation", TRUE,
                                      "y-expand", TRUE,
                                      NULL);

  self->sections = sections;
  self->swipe_tracker = shell_swipe_tracker_new (CLUTTER_ACTOR (self),
                                                 CLUTTER_ORIENTATION_HORIZONTAL,
                                                 SHELL_ACTION_MODE_NORMAL |
                                                 SHELL_ACTION_MODE_OVERVIEW,
                                                 TRUE, TRUE,
                                                 CLUTTER_PHASE_BUBBLE,
                                                 "EmojiPager swipe tracker");
  g_signal_connect (self->swipe_tracker, "begin", G_CALLBACK (on_pager_swipe_begin), self);
  g_signal_connect (self->swipe_tracker, "update", G_CALLBACK (on_pager_swipe_update), self);
  g_signal_connect (self->swipe_tracker, "end", G_CALLBACK (on_pager_swipe_end), self);
  g_signal_connect (self, "notify::visible", G_CALLBACK (on_pager_visible_changed), NULL);

  return self;
}

/* The emoji panel: pages of emoji with a row of section buttons */

typedef struct _ShellOskKeyboard ShellOskKeyboard;

#define OSK_TYPE_EMOJI_SELECTION (osk_emoji_selection_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskEmojiSelection, osk_emoji_selection, OSK, EMOJI_SELECTION, StWidget)

struct _ShellOskEmojiSelection
{
  StWidget parent_instance;

  ClutterLayoutManager *grid;
  EmojiSection sections[N_EMOJI_SECTIONS];
  ClutterActor *pager_box;
  ShellOskEmojiPager *pager;
  ShellPageIndicators *page_indicator;
  ClutterActor *bottom_row;
  int cur_page;

  ShellOskKeyboard *keyboard;
};

G_DEFINE_FINAL_TYPE (ShellOskEmojiSelection, osk_emoji_selection, ST_TYPE_WIDGET)

static void keyboard_toggle_emoji   (ShellOskKeyboard *self);
static void keyboard_close          (ShellOskKeyboard *self,
                                     gboolean       immediate);
static void keyboard_commit_emoji   (ShellOskKeyboard *self,
                                     const char    *emoji);

static void
selection_update_indicator_position (ShellOskEmojiSelection *self)
{
  float width = clutter_actor_get_width (CLUTTER_ACTOR (self->pager));
  float offset = width > 0 ? self->pager->delta / width : 0;

  shell_page_indicators_set_current_position (self->page_indicator, self->cur_page - offset);
}

static void
on_selection_page_changed (ShellOskEmojiPager     *pager,
                           const char             *section_label,
                           int                    page,
                           int                    n_pages,
                           ShellOskEmojiSelection *self)
{
  self->cur_page = page;
  shell_page_indicators_set_n_pages (self->page_indicator, n_pages);
  selection_update_indicator_position (self);

  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    {
      if (self->sections[i].button)
        osk_key_set_latched (self->sections[i].button,
                             g_strcmp0 (section_label, self->sections[i].label) == 0);
    }
}

static EmojiSection *
selection_find_section (ShellOskEmojiSelection *self,
                        const char             *name)
{
  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    {
      if (g_strcmp0 (self->sections[i].first, name) == 0)
        return &self->sections[i];
    }

  return NULL;
}

static void
selection_populate_sections (ShellOskEmojiSelection *self)
{
  g_autoptr (JsonNode) root = load_json_resource ("emoji");
  g_autoptr (GPtrArray) variants = g_ptr_array_new_with_free_func (g_free);
  EmojiSection *current_section = NULL;
  JsonArray *emoji;
  guint n, current_key = 0;

  if (!root || !JSON_NODE_HOLDS_ARRAY (root))
    return;

  emoji = json_node_get_array (root);
  n = json_array_get_length (emoji);

  for (guint i = 0; i < n; i++)
    {
      JsonObject *current = json_array_get_object_element (emoji, current_key);
      JsonObject *item = json_array_get_object_element (emoji, i);
      const char *current_name = json_get_string (current, "name");
      const char *name = json_get_string (item, "name");
      EmojiSection *section;
      EmojiKey *key;

      if (!current_name || !name)
        continue;

      /* Group the variants of an emoji, they go in the key's popup */
      if (g_str_has_prefix (name, current_name))
        {
          g_ptr_array_add (variants, g_strdup (json_get_string (item, "char")));
          if (i < n - 1)
            continue;
        }

      section = selection_find_section (self, current_name);
      if (section)
        current_section = section;

      if (current_section)
        {
          key = g_new0 (EmojiKey, 1);
          key->label = g_strconcat (json_get_string (current, "char"), "\xef\xb8\x8f", NULL);
          g_ptr_array_add (variants, NULL);
          key->variants = (char **) g_ptr_array_steal (variants, NULL);
          g_ptr_array_add (current_section->keys, key);
        }

      g_ptr_array_set_size (variants, 0);
      current_key = i;
    }
}

static void
on_abc_released (ShellOskKey            *key,
                 ShellOskEmojiSelection *self)
{
  keyboard_toggle_emoji (self->keyboard);
}

static void
on_section_released (ShellOskKey            *key,
                     ShellOskEmojiSelection *self)
{
  EmojiSection *section = g_object_get_data (G_OBJECT (key), "shell-osk-section");

  osk_emoji_pager_set_current_section (self->pager, section, 0);
}

static void
on_emoji_hide_released (ShellOskKey            *key,
                        ShellOskEmojiSelection *self)
{
  keyboard_close (self->keyboard, TRUE);
}

static ClutterActor *
selection_create_bottom_row (ShellOskEmojiSelection *self)
{
  ShellOskKeyContainer *row = osk_key_container_new ();
  ClutterActor *actor;
  ShellOskKey *key;

  osk_key_container_append_row (row);

  key = osk_key_new (NULL, "ABC", NULL, 0, TRUE, NULL);
  st_widget_add_style_class_name (ST_WIDGET (key->key_button), "default-key");
  g_signal_connect (key, "released", G_CALLBACK (on_abc_released), self);
  osk_key_container_append_key (row, CLUTTER_ACTOR (key), 1.5, 1, 0);

  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    {
      EmojiSection *section = &self->sections[i];

      key = osk_key_new (NULL, section->label, NULL, 0, FALSE, NULL);
      g_object_set_data (G_OBJECT (key), "shell-osk-section", section);
      g_signal_connect (key, "released", G_CALLBACK (on_section_released), self);
      osk_key_container_append_key (row, CLUTTER_ACTOR (key), 1, 1, 0);
      section->button = key;
    }

  key = osk_key_new (NULL, NULL, "osk-hide-symbolic", 0, TRUE, NULL);
  st_widget_add_style_class_name (ST_WIDGET (key->key_button), "default-key");
  st_widget_add_style_class_name (ST_WIDGET (key->key_button), "hide-key");
  g_signal_connect (key, "released", G_CALLBACK (on_emoji_hide_released), self);
  osk_key_container_append_key (row, CLUTTER_ACTOR (key), 1, 1, 0);

  actor = aspect_container_new (TRUE);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (row));

  return actor;
}

static void
on_pager_emoji (ShellOskEmojiPager     *pager,
                const char             *str,
                ShellOskEmojiSelection *self)
{
  keyboard_commit_emoji (self->keyboard, str);
}

static void
on_pager_delta_changed (ShellOskEmojiSelection *self)
{
  selection_update_indicator_position (self);
}

static void
osk_emoji_selection_set_ratio (ShellOskEmojiSelection *self,
                               float                  n_cols,
                               float                  n_rows)
{
  int rows = (int) floorf (n_rows);

  osk_emoji_pager_set_ratio (self->pager, (int) floorf (n_cols), rows - 1);
  osk_aspect_container_set_ratio (OSK_ASPECT_CONTAINER (self->bottom_row), n_cols, 1);

  /* (Re)attach, so the emoji panel fits the ratio and the bottom row takes
   * one row */
  if (clutter_actor_get_parent (self->pager_box))
    clutter_actor_remove_child (CLUTTER_ACTOR (self), self->pager_box);
  if (clutter_actor_get_parent (self->bottom_row))
    clutter_actor_remove_child (CLUTTER_ACTOR (self), self->bottom_row);

  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (self->grid), self->pager_box,
                              0, 0, 1, MAX (rows - 1, 1));
  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (self->grid), self->bottom_row,
                              0, MAX (rows - 1, 1), 1, 1);
}

static void
osk_emoji_selection_map (ClutterActor *actor)
{
  ShellOskEmojiSelection *self = OSK_EMOJI_SELECTION (actor);

  osk_emoji_pager_set_current_page (self->pager, 0);

  CLUTTER_ACTOR_CLASS (osk_emoji_selection_parent_class)->map (actor);
}

static void
osk_emoji_selection_finalize (GObject *object)
{
  ShellOskEmojiSelection *self = OSK_EMOJI_SELECTION (object);

  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    g_ptr_array_unref (self->sections[i].keys);

  G_OBJECT_CLASS (osk_emoji_selection_parent_class)->finalize (object);
}

static void
osk_emoji_selection_class_init (ShellOskEmojiSelectionClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = osk_emoji_selection_finalize;
  CLUTTER_ACTOR_CLASS (klass)->map = osk_emoji_selection_map;
}

static void
osk_emoji_selection_init (ShellOskEmojiSelection *self)
{
  for (guint i = 0; i < N_EMOJI_SECTIONS; i++)
    {
      self->sections[i].first = emoji_sections[i].first;
      self->sections[i].label = emoji_sections[i].label;
      self->sections[i].keys = g_ptr_array_new_with_free_func ((GDestroyNotify) emoji_key_free);
    }
}

static ShellOskEmojiSelection *
osk_emoji_selection_new (ShellOskKeyboard *keyboard)
{
  ClutterLayoutManager *grid = homogeneous_grid_new ();
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ShellOskEmojiSelection *self =
    g_object_new (OSK_TYPE_EMOJI_SELECTION,
                  "layout-manager", grid,
                  "style-class", "emoji-panel",
                  "x-expand", TRUE,
                  "y-expand", TRUE,
                  "text-direction", clutter_actor_get_text_direction (stage),
                  NULL);

  self->grid = grid;
  self->keyboard = keyboard;
  selection_populate_sections (self);

  self->pager_box = g_object_new (CLUTTER_TYPE_ACTOR,
                                  "layout-manager",
                                  g_object_new (CLUTTER_TYPE_BOX_LAYOUT,
                                                "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                                NULL),
                                  NULL);

  self->pager = osk_emoji_pager_new (self->sections);
  g_signal_connect (self->pager, "page-changed",
                    G_CALLBACK (on_selection_page_changed), self);
  g_signal_connect (self->pager, "emoji", G_CALLBACK (on_pager_emoji), self);
  g_signal_connect_swapped (self->pager, "notify::delta",
                            G_CALLBACK (on_pager_delta_changed), self);
  clutter_actor_add_child (self->pager_box, CLUTTER_ACTOR (self->pager));

  self->page_indicator = shell_page_indicators_new (CLUTTER_ORIENTATION_HORIZONTAL);
  clutter_actor_set_y_expand (CLUTTER_ACTOR (self->page_indicator), FALSE);
  clutter_actor_set_y_align (CLUTTER_ACTOR (self->page_indicator), CLUTTER_ACTOR_ALIGN_START);
  clutter_actor_add_child (self->pager_box, CLUTTER_ACTOR (self->page_indicator));
  shell_page_indicators_set_indicators_reactive (self->page_indicator, FALSE);

  self->bottom_row = selection_create_bottom_row (self);

  return self;
}

/* The keyboard */

#define OSK_TYPE_KEYBOARD (osk_keyboard_get_type ())
G_DECLARE_FINAL_TYPE (ShellOskKeyboard, osk_keyboard, OSK, KEYBOARD, StBoxLayout)

struct _ShellOskKeyboard
{
  StBoxLayout parent_instance;

  gboolean focus_in_extended_keys;
  gboolean emoji_active;
  gboolean emoji_visible;
  ShellPopupMenuBase *language_popup;

  MetaWindow *focus_window;
  float focus_window_start_y;

  gboolean latched;
  GArray *modifiers; /* keyvals */
  GHashTable *modifier_keys; /* keyval -> GPtrArray of OskKey */
  gboolean long_pressed;

  ClutterActor *suggestions;
  ClutterActor *aspect_container;
  ShellOskEmojiSelection *emoji_selection;
  ClutterActor *current_layout;
  GHashTable *layers; /* level name -> OskKeyContainer */
  ShellOskKeyContainer *current_page;

  /* Where the text cursor is */
  MetaWindow *current_window;
  gboolean have_rect;
  graphene_rect_t rect;
  gboolean ignore_window_moved;

  guint show_idle_id;
  gboolean keyboard_visible;
  gboolean keyboard_requested;
  guint keyboard_resting_id;
  gulong keyboard_height_notify_id;
  gboolean gesture_in_progress;
  gulong surrounding_text_id;

  /* Sending keys */
  ClutterVirtualInputDevice *virtual_device;
  ClutterInputContentPurpose purpose;
  ClutterInputContentHintFlags content_hints;
  gboolean osk_completion_enabled;
  gboolean delete_enabled;
  int times_deleted;
  gboolean backspace_pressed;
  gulong surrounding_update_id;
  guint surrounding_update_timeout_id;
  char *pending_text;
  guint pending_cursor;
};

enum
{
  KEYBOARD_VISIBILITY_CHANGED,
  KEYBOARD_N_SIGNALS
};

static guint keyboard_signals[KEYBOARD_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellOskKeyboard, osk_keyboard, ST_TYPE_BOX_LAYOUT)

static ClutterActor *
keyboard_box (void)
{
  return shell_layout_manager_get_keyboard_box (shell_layout_manager_get_default ());
}

static gboolean
keyboard_is_visible (ShellOskKeyboard *self)
{
  return self->keyboard_visible && clutter_actor_is_visible (CLUTTER_ACTOR (self));
}

static void keyboard_update_keys            (ShellOskKeyboard *self);
static void keyboard_set_active_level       (ShellOskKeyboard *self,
                                             const char    *level);
static void keyboard_update_level_from_hints (ShellOskKeyboard *self,
                                              gboolean       user_input_happened);
static void keyboard_open                   (ShellOskKeyboard *self,
                                             gboolean       immediate);
static void keyboard_set_cursor_location    (ShellOskKeyboard *self,
                                             MetaWindow    *window,
                                             float          x,
                                             float          y,
                                             float          w,
                                             float          h);

/* Sending keys */

static void
keyval_press (ShellOskKeyboard *self,
              guint            keyval)
{
  clutter_virtual_input_device_notify_keyval (self->virtual_device,
                                              (uint64_t) clutter_get_current_event_time () * 1000,
                                              keyval, CLUTTER_KEY_STATE_PRESSED);
}

static void
keyval_release (ShellOskKeyboard *self,
                guint            keyval)
{
  clutter_virtual_input_device_notify_keyval (self->virtual_device,
                                              (uint64_t) clutter_get_current_event_time () * 1000,
                                              keyval, CLUTTER_KEY_STATE_RELEASED);
}

static const char *
keyboard_current_group (void)
{
  ShellInputSourceManager *manager = shell_input_source_manager_get_default ();
  ShellInputSource *source = shell_input_source_manager_get_current_source (manager);
  const char *xkb_id;

  if (!source)
    return "us";

  /* For Korean with Hangul mode off, use the 'us' keymap */
  if (g_strcmp0 (shell_input_source_get_id (source), "hangul") == 0)
    {
      IBusPropList *props = shell_input_source_get_properties (source);
      IBusProperty *prop;

      for (guint i = 0; props && (prop = ibus_prop_list_get (props, i)) != NULL; i++)
        {
          if (g_strcmp0 (ibus_property_get_key (prop), "InputMode") == 0 &&
              ibus_property_get_prop_type (prop) == PROP_TYPE_TOGGLE &&
              ibus_property_get_state (prop) != PROP_STATE_CHECKED)
            return "us";
        }
    }

  xkb_id = shell_input_source_get_xkb_id (source);
  return xkb_id ? xkb_id : "us";
}

static GArray *
keyvals_from_string (const char *str)
{
  GArray *keyvals = g_array_new (FALSE, FALSE, sizeof (guint));

  for (const char *p = str; p && *p; p = g_utf8_next_char (p))
    {
      guint keyval = clutter_unicode_to_keysym (g_utf8_get_char (p));

      g_array_append_val (keyvals, keyval);
    }

  return keyvals;
}

static void
forward_modifiers (ShellOskKeyboard *self,
                   gboolean         press)
{
  for (guint i = 0; i < self->modifiers->len; i++)
    {
      guint keyval = g_array_index (self->modifiers, guint, i);

      if (press)
        keyval_press (self, keyval);
      else
        keyval_release (self, keyval);
    }
}

static void disable_all_modifiers (ShellOskKeyboard *self);

typedef struct
{
  GWeakRef keyboard;
  GArray *keyvals;
  guint index;
  gboolean after_commit;
} CommitData;

static void
commit_data_free (CommitData *data)
{
  g_weak_ref_clear (&data->keyboard);
  g_array_unref (data->keyvals);
  g_free (data);
}

static void
committed (ShellOskKeyboard *self,
           gboolean         after_commit)
{
  if (!after_commit)
    return;

  disable_all_modifiers (self);
  keyboard_update_level_from_hints (self, TRUE);
}

static void commit_next_virtual_key (CommitData *data);

static void
on_virtual_key_done (gboolean handled,
                     gpointer user_data)
{
  CommitData *data = user_data;
  g_autoptr (ShellOskKeyboard) self = g_weak_ref_get (&data->keyboard);
  guint keyval;

  if (!self)
    {
      commit_data_free (data);
      return;
    }

  keyval = g_array_index (data->keyvals, guint, data->index);
  if (!handled)
    {
      keyval_press (self, keyval);
      keyval_release (self, keyval);
    }

  data->index++;
  commit_next_virtual_key (data);
}

static void
commit_next_virtual_key (CommitData *data)
{
  g_autoptr (ShellOskKeyboard) self = g_weak_ref_get (&data->keyboard);
  ShellInputMethod *im = get_input_method ();

  if (!self || data->index >= data->keyvals->len || !im)
    {
      if (self)
        committed (self, data->after_commit);
      commit_data_free (data);
      return;
    }

  im_handle_virtual_key (im, g_array_index (data->keyvals, guint, data->index),
                         on_virtual_key_done, data);
}

/* Types @str. With @use_modifiers the latched modifier keys apply, and
 * are released afterwards. */
static void
keyboard_commit (ShellOskKeyboard *self,
                 const char       *str,
                 gboolean         use_modifiers)
{
  ShellInputMethod *im = get_input_method ();
  ShellInputSourceManager *manager = shell_input_source_manager_get_default ();
  ShellInputSource *source = shell_input_source_manager_get_current_source (manager);
  g_autoptr (GArray) keyvals = keyvals_from_string (str);
  gboolean have_modifiers = use_modifiers && self->modifiers->len > 0;
  CommitData *data;

  /* Without IM focus (e.g. X11 clients), or with modifiers in use, send
   * raw key events */
  if (!im || !im->current_focus || have_modifiers)
    {
      if (use_modifiers)
        forward_modifiers (self, TRUE);

      for (guint i = 0; i < keyvals->len; i++)
        {
          keyval_press (self, g_array_index (keyvals, guint, i));
          keyval_release (self, g_array_index (keyvals, guint, i));
        }

      if (use_modifiers)
        forward_modifiers (self, FALSE);

      committed (self, use_modifiers);
      return;
    }

  /* With OSK completion, or an IBus source that needs the input, feed the
   * keys to the input method */
  if (self->osk_completion_enabled ||
      (source && g_strcmp0 (shell_input_source_get_source_type (source), "ibus") == 0))
    {
      data = g_new0 (CommitData, 1);
      g_weak_ref_init (&data->keyboard, self);
      data->keyvals = g_steal_pointer (&keyvals);
      data->after_commit = use_modifiers;
      commit_next_virtual_key (data);
      return;
    }

  clutter_input_method_commit (CLUTTER_INPUT_METHOD (im), str);
  committed (self, use_modifiers);
}

static void
keyboard_commit_emoji (ShellOskKeyboard *self,
                       const char       *emoji)
{
  keyboard_commit (self, emoji, FALSE);
}

static void
on_completion_enabled (GObject      *source,
                       GAsyncResult *result,
                       gpointer      user_data)
{
  GWeakRef *ref = user_data;
  g_autoptr (ShellOskKeyboard) self = g_weak_ref_get (ref);
  g_autoptr (GError) error = NULL;
  gboolean enabled;
  ShellInputMethod *im;

  enabled = shell_ibus_manager_set_completion_enabled_finish (SHELL_IBUS_MANAGER (source),
                                                              result, &error);
  g_weak_ref_clear (ref);
  g_free (ref);

  if (error)
    g_warning ("On-screen keyboard: could not change OSK completion: %s", error->message);

  if (self)
    self->osk_completion_enabled = enabled;

  im = get_input_method ();
  if (im)
    im_update (im);
}

static void
keyboard_set_osk_completion (ShellOskKeyboard *self,
                             gboolean         enabled)
{
  GWeakRef *ref;

  if (self->osk_completion_enabled == enabled)
    return;

  ref = g_new0 (GWeakRef, 1);
  g_weak_ref_init (ref, self);
  shell_ibus_manager_set_completion_enabled (shell_ibus_manager_get_default (),
                                             enabled, NULL,
                                             on_completion_enabled, ref);
}

/* The character index where the word before @cursor starts, including the
 * whitespace before it */
static guint
previous_word_position (const char *text,
                        guint       cursor)
{
  glong n_chars;
  g_autofree gunichar *chars = g_utf8_to_ucs4_fast (text, -1, &n_chars);
  guint i = MIN (cursor, (guint) n_chars);

  while (i > 0 && g_unichar_isspace (chars[i - 1]))
    i--;
  if (i == 0 || g_unichar_isspace (chars[i - 1]))
    return 0;
  while (i > 0 && !g_unichar_isspace (chars[i - 1]))
    i--;
  if (i == 0)
    return 0;
  while (i > 0 && g_unichar_isspace (chars[i - 1]))
    i--;

  return i;
}

static void
delete_surrounding (ShellOskKeyboard *self,
                    const char       *text,
                    guint            cursor,
                    guint            anchor)
{
  ShellInputMethod *im = get_input_method ();
  int offset;
  guint len;

  if (!im || (cursor == 0 && anchor == 0))
    return;

  if (cursor > anchor)
    {
      offset = (int) anchor - (int) cursor;
      len = -offset;
    }
  else if (cursor < anchor)
    {
      offset = 0;
      len = anchor - cursor;
    }
  else if (self->times_deleted < BACKSPACE_WORD_DELETE_THRESHOLD)
    {
      offset = -1;
      len = 1;
    }
  else
    {
      guint word_length = cursor - previous_word_position (text, cursor);

      offset = -(int) word_length;
      len = word_length;
    }

  self->times_deleted++;
  clutter_input_method_delete_surrounding (CLUTTER_INPUT_METHOD (im), offset, len);
}

static void
on_delete_timeout (gpointer user_data)
{
  ShellOskKeyboard *self = user_data;

  self->surrounding_update_timeout_id = 0;
  delete_surrounding (self, self->pending_text, self->pending_cursor, self->pending_cursor);
}

static void
on_surrounding_text_for_delete (ShellInputMethod *im,
                                ShellOskKeyboard *self)
{
  guint cursor, anchor;
  const char *text = shell_input_method_get_surrounding_text (im, &cursor, &anchor);

  if (self->times_deleted == 0)
    {
      delete_surrounding (self, text, cursor, anchor);
      return;
    }

  g_clear_handle_id (&self->surrounding_update_timeout_id, g_source_remove);
  g_free (self->pending_text);
  self->pending_text = g_strdup (text);
  self->pending_cursor = cursor;
  self->surrounding_update_timeout_id =
    g_timeout_add_once (KEY_RELEASE_TIMEOUT, on_delete_timeout, self);
  g_source_set_name_by_id (self->surrounding_update_timeout_id, "[nitronic-shell] keyboard delete repeat");
}

static void
keyboard_toggle_delete (ShellOskKeyboard *self,
                        gboolean         enabled)
{
  ShellInputMethod *im = get_input_method ();

  if (self->delete_enabled == enabled)
    return;

  self->delete_enabled = enabled;
  self->times_deleted = 0;

  /* Without IM focus, in the middle of pre-edit or in a terminal, fall back
   * to key presses */
  if (enabled &&
      (!im || !im->current_focus || shell_input_method_has_preedit (im) ||
       self->purpose == CLUTTER_INPUT_CONTENT_PURPOSE_TERMINAL))
    {
      keyval_press (self, CLUTTER_KEY_BackSpace);
      self->backspace_pressed = TRUE;
      return;
    }

  if (!enabled && self->backspace_pressed)
    {
      keyval_release (self, CLUTTER_KEY_BackSpace);
      self->backspace_pressed = FALSE;
      return;
    }

  if (enabled)
    {
      guint cursor, anchor;
      const char *text;

      self->surrounding_update_id =
        g_signal_connect (im, "surrounding-text-set",
                          G_CALLBACK (on_surrounding_text_for_delete), self);

      text = shell_input_method_get_surrounding_text (im, &cursor, &anchor);
      if (text)
        delete_surrounding (self, text, cursor, anchor);
      else
        clutter_input_method_request_surrounding (CLUTTER_INPUT_METHOD (im));
    }
  else
    {
      if (im)
        g_clear_signal_handler (&self->surrounding_update_id, im);
      g_clear_handle_id (&self->surrounding_update_timeout_id, g_source_remove);
    }
}

/* Modifiers and levels */

static void
set_modifier_enabled (ShellOskKeyboard *self,
                      guint            keyval,
                      gboolean         enabled)
{
  GPtrArray *keys = g_hash_table_lookup (self->modifier_keys, GUINT_TO_POINTER (keyval));

  for (guint i = 0; i < self->modifiers->len; i++)
    {
      if (g_array_index (self->modifiers, guint, i) == keyval)
        {
          g_array_remove_index (self->modifiers, i);
          break;
        }
    }

  if (enabled)
    g_array_append_val (self->modifiers, keyval);

  for (guint i = 0; keys && i < keys->len; i++)
    osk_key_set_latched (g_ptr_array_index (keys, i), enabled);
}

static gboolean
modifier_enabled (ShellOskKeyboard *self,
                  guint            keyval)
{
  for (guint i = 0; i < self->modifiers->len; i++)
    {
      if (g_array_index (self->modifiers, guint, i) == keyval)
        return TRUE;
    }

  return FALSE;
}

static void
disable_all_modifiers (ShellOskKeyboard *self)
{
  while (self->modifiers->len > 0)
    set_modifier_enabled (self, g_array_index (self->modifiers, guint, 0), FALSE);
}

static void
set_current_level_latched (ShellOskKeyContainer *level,
                           gboolean             latched)
{
  for (guint i = 0; i < level->shift_keys->len; i++)
    {
      ShellOskKey *key = g_ptr_array_index (level->shift_keys, i);

      osk_key_set_latched (key, latched);
      osk_key_set_icon_name (key, latched ? "osk-caps-lock-symbolic" : "osk-shift-symbolic");
    }
}

static void
keyboard_set_latched (ShellOskKeyboard *self,
                      gboolean         latched)
{
  self->latched = latched;
  if (self->current_page)
    set_current_level_latched (self->current_page, latched);
}

static void
update_current_page_visible (ShellOskKeyboard *self)
{
  if (self->current_page)
    shell_actor_set_visible (CLUTTER_ACTOR (self->current_page), !self->emoji_active);
}

static void
keyboard_set_emoji_active (ShellOskKeyboard *self,
                           gboolean         active)
{
  self->emoji_active = active;
  shell_actor_set_visible (CLUTTER_ACTOR (self->emoji_selection), active);
  update_current_page_visible (self);
}

static void
keyboard_toggle_emoji (ShellOskKeyboard *self)
{
  keyboard_set_emoji_active (self, !self->emoji_active);
}

static void
on_current_page_destroyed (ShellOskKeyboard *self)
{
  self->current_page = NULL;
}

static void
keyboard_set_active_level (ShellOskKeyboard *self,
                           const char       *level_name)
{
  ShellOskKeyContainer *level = self->layers
    ? g_hash_table_lookup (self->layers, level_name) : NULL;

  if (!level)
    return;

  if (self->current_page == level)
    {
      update_current_page_visible (self);
      return;
    }

  if (self->current_page)
    {
      set_current_level_latched (self->current_page, FALSE);
      g_signal_handlers_disconnect_by_func (self->current_page,
                                            on_current_page_destroyed, self);
      clutter_actor_hide (CLUTTER_ACTOR (self->current_page));
    }

  disable_all_modifiers (self);
  self->current_page = level;
  g_signal_connect_swapped (level, "destroy", G_CALLBACK (on_current_page_destroyed), self);
  update_current_page_visible (self);

  osk_aspect_container_set_ratio (OSK_ASPECT_CONTAINER (self->aspect_container),
                                  level->max_cols, level->n_rows);
  osk_emoji_selection_set_ratio (self->emoji_selection, level->max_cols, level->n_rows);
}

static gboolean
should_show_emoji (ShellOskKeyboard *self)
{
  if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_NO_EMOJI)
    return FALSE;

  return self->purpose == CLUTTER_INPUT_CONTENT_PURPOSE_NORMAL ||
         self->purpose == CLUTTER_INPUT_CONTENT_PURPOSE_ALPHA ||
         self->purpose == CLUTTER_INPUT_CONTENT_PURPOSE_PASSWORD ||
         self->purpose == CLUTTER_INPUT_CONTENT_PURPOSE_TERMINAL;
}

static void
on_surrounding_text_for_level (ShellInputMethod *im,
                               ShellOskKeyboard *self)
{
  guint cursor;
  const char *text = shell_input_method_get_surrounding_text (im, &cursor, NULL);

  g_clear_signal_handler (&self->surrounding_text_id, im);

  if (!text || cursor == 0)
    {
      /* First character in the buffer */
      keyboard_set_active_level (self, "shift");
      return;
    }
  else
    {
      g_autofree char *before = g_utf8_substring (text, 0, cursor);
      g_autofree char *trimmed = g_strdup (before);
      gsize len = strlen (before);

      g_strchomp (trimmed);

      if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_TITLECASE)
        {
          if (len > 0 && before[len - 1] == ' ')
            keyboard_set_active_level (self, "shift");
          else
            keyboard_set_active_level (self, "default");
        }
      else if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_AUTO_CAPITALIZATION)
        {
          gsize tlen = strlen (trimmed);

          if (tlen > 0 && trimmed[tlen - 1] == '.')
            keyboard_set_active_level (self, "shift");
          else
            keyboard_set_active_level (self, "default");
        }
    }
}

static void
keyboard_update_level_from_hints (ShellOskKeyboard *self,
                                  gboolean         user_input_happened)
{
  ShellInputMethod *im;

  /* With the latch on, the level stays */
  if (self->latched)
    return;

  if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_LOWERCASE)
    {
      keyboard_set_active_level (self, "default");
      return;
    }

  if (!self->layers || !g_hash_table_contains (self->layers, "shift"))
    return;

  if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_UPPERCASE)
    {
      keyboard_set_active_level (self, "shift");
      return;
    }

  im = get_input_method ();
  if (im && (self->content_hints & (CLUTTER_INPUT_CONTENT_HINT_AUTO_CAPITALIZATION |
                                    CLUTTER_INPUT_CONTENT_HINT_TITLECASE)))
    {
      if (self->surrounding_text_id)
        return;

      self->surrounding_text_id =
        g_signal_connect (im, "surrounding-text-set",
                          G_CALLBACK (on_surrounding_text_for_level), self);
      clutter_input_method_request_surrounding (CLUTTER_INPUT_METHOD (im));
      return;
    }

  if (user_input_happened && self->current_page &&
      self->current_page == g_hash_table_lookup (self->layers, "shift"))
    keyboard_set_active_level (self, "default");
}

/* Building the layout */

typedef struct
{
  ShellOskKeyboard *keyboard;
  ShellOskKey *key;
  char *action;
  char *level;
  char *icon_name;
  guint keyval;
} KeyAction;

static void
key_action_free (KeyAction *action)
{
  g_free (action->action);
  g_free (action->level);
  g_free (action->icon_name);
  g_free (action);
}

static void
keyboard_popup_language_menu (ShellOskKeyboard *self,
                              ClutterActor     *key_actor);

static void
on_action_key_released (ShellOskKey *key,
                        KeyAction   *action)
{
  ShellOskKeyboard *self = action->keyboard;

  if (g_str_equal (action->action, "hide"))
    {
      keyboard_close (self, TRUE);
      keyboard_update_level_from_hints (self, TRUE);
    }
  else if (g_str_equal (action->action, "languageMenu"))
    {
      keyboard_popup_language_menu (self, CLUTTER_ACTOR (key));
    }
  else if (g_str_equal (action->action, "emoji"))
    {
      keyboard_toggle_emoji (self);
    }
  else if (g_str_equal (action->action, "modifier"))
    {
      set_modifier_enabled (self, action->keyval, !modifier_enabled (self, action->keyval));
    }
  else if (g_str_equal (action->action, "delete"))
    {
      keyboard_toggle_delete (self, TRUE);
      keyboard_toggle_delete (self, FALSE);
      keyboard_update_level_from_hints (self, TRUE);
    }
  else if (!self->long_pressed && g_str_equal (action->action, "levelSwitch") &&
           action->level)
    {
      keyboard_set_active_level (self, action->level);
      keyboard_set_latched (self, FALSE);
    }

  self->long_pressed = FALSE;
}

static void
on_shift_long_press (ShellOskKey *key,
                     KeyAction   *action)
{
  ShellOskKeyboard *self = action->keyboard;

  keyboard_set_active_level (self, action->level);
  keyboard_set_latched (self, TRUE);
  self->long_pressed = TRUE;
}

static void
on_delete_long_press (ShellOskKey *key,
                      KeyAction   *action)
{
  keyboard_toggle_delete (action->keyboard, TRUE);
}

static void
on_keyval_key (ShellOskKey      *key,
               guint            keyval,
               ShellOskKeyboard *self)
{
  keyval_press (self, keyval);
  keyval_release (self, keyval);
  keyboard_update_level_from_hints (self, TRUE);
}

static void
on_commit_key (ShellOskKey      *key,
               const char       *str,
               ShellOskKeyboard *self)
{
  keyboard_commit (self, str, TRUE);
}

static void
keyboard_add_row_keys (ShellOskKeyboard     *self,
                       JsonArray            *keys,
                       ShellOskKeyContainer *level)
{
  double accumulated_width = 0;
  guint n = json_array_get_length (keys);

  for (guint i = 0; i < n; i++)
    {
      JsonObject *key = json_array_get_object_element (keys, i);
      JsonArray *strings = json_object_has_member (key, "strings")
        ? json_object_get_array_member (key, "strings") : NULL;
      g_autoptr (GPtrArray) extended = g_ptr_array_new ();
      const char *action = json_get_string (key, "action");
      const char *icon_name = json_get_string (key, "iconName");
      const char *keyval_str = json_get_string (key, "keyval");
      const char *commit_string = NULL;
      double width = json_get_number (key, "width", 1);
      guint keyval = keyval_str ? (guint) g_ascii_strtoull (keyval_str, NULL, 16) : 0;
      ShellOskKey *button;

      if (strings && json_array_get_length (strings) > 0)
        {
          commit_string = json_array_get_string_element (strings, 0);
          for (guint s = 1; s < json_array_get_length (strings); s++)
            g_ptr_array_add (extended, (gpointer) json_array_get_string_element (strings, s));
        }
      g_ptr_array_add (extended, NULL);

      if (g_strcmp0 (action, "emoji") == 0 && !self->emoji_visible)
        {
          accumulated_width = width;
          continue;
        }

      if (accumulated_width > 0)
        {
          /* Pass the width on to the next key */
          width += accumulated_width;
          accumulated_width = 0;
        }

      button = osk_key_new (commit_string, json_get_string (key, "label"), icon_name,
                            keyval, action != NULL,
                            (const char * const *) extended->pdata);

      if (action)
        {
          KeyAction *data = g_new0 (KeyAction, 1);

          data->keyboard = self;
          data->key = button;
          data->action = g_strdup (action);
          data->level = g_strdup (json_get_string (key, "level"));
          data->icon_name = g_strdup (icon_name);
          data->keyval = keyval;
          g_object_set_data_full (G_OBJECT (button), "shell-osk-action", data,
                                  (GDestroyNotify) key_action_free);

          g_signal_connect (button, "released", G_CALLBACK (on_action_key_released), data);

          if (g_str_equal (action, "levelSwitch") &&
              g_strcmp0 (icon_name, "osk-shift-symbolic") == 0)
            {
              g_ptr_array_add (level->shift_keys, button);
              if (g_strcmp0 (data->level, "shift") == 0)
                g_signal_connect (button, "long-press", G_CALLBACK (on_shift_long_press), data);
            }

          if (g_str_equal (action, "delete"))
            g_signal_connect (button, "long-press", G_CALLBACK (on_delete_long_press), data);

          if (g_str_equal (action, "modifier"))
            {
              GPtrArray *mod_keys = g_hash_table_lookup (self->modifier_keys,
                                                         GUINT_TO_POINTER (keyval));

              if (!mod_keys)
                {
                  mod_keys = g_ptr_array_new ();
                  g_hash_table_insert (self->modifier_keys, GUINT_TO_POINTER (keyval), mod_keys);
                }
              g_ptr_array_add (mod_keys, button);
            }
        }
      else if (keyval)
        {
          g_signal_connect (button, "keyval", G_CALLBACK (on_keyval_key), self);
        }
      else
        {
          g_signal_connect (button, "commit", G_CALLBACK (on_commit_key), self);
        }

      if (action || keyval)
        st_widget_add_style_class_name (ST_WIDGET (button->key_button), "default-key");

      osk_key_container_append_key (level, CLUTTER_ACTOR (button), width,
                                    json_get_number (key, "height", 1),
                                    json_get_number (key, "leftOffset", 0));
    }
}

static JsonNode *
load_model (const char                 *group,
            ClutterInputContentPurpose  purpose)
{
  g_autoptr (GPtrArray) groups = NULL;
  const char *fixed = NULL;

  switch (purpose)
    {
    case CLUTTER_INPUT_CONTENT_PURPOSE_DIGITS:
      fixed = "digits";
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_NUMBER:
      fixed = "number";
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_PHONE:
      fixed = "phone";
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_EMAIL:
      fixed = "email";
      break;
    case CLUTTER_INPUT_CONTENT_PURPOSE_URL:
      fixed = "url";
      break;
    default:
      break;
    }

  if (fixed)
    return load_json_resource (fixed);

  groups = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (groups, g_strdup (group));
  if (strchr (group, '+'))
    g_ptr_array_add (groups, g_strndup (group, strchr (group, '+') - group));
  g_ptr_array_add (groups, g_strdup ("us"));

  for (guint i = 0; i < groups->len; i++)
    {
      const char *name = g_ptr_array_index (groups, i);
      g_autofree char *extended = NULL;
      JsonNode *model;

      if (purpose == CLUTTER_INPUT_CONTENT_PURPOSE_TERMINAL)
        name = extended = g_strconcat (name, "-extended", NULL);

      model = load_json_resource (name);
      if (model && JSON_NODE_HOLDS_OBJECT (model))
        return model;
      g_clear_pointer (&model, json_node_unref);
    }

  return NULL;
}

static void
keyboard_update_layout (ShellOskKeyboard *self)
{
  g_autoptr (JsonNode) model = load_model (keyboard_current_group (), self->purpose);
  ClutterActor *new_layout;
  GHashTable *layers;
  JsonArray *levels;

  if (!model)
    return;

  self->emoji_visible = should_show_emoji (self);
  g_array_set_size (self->modifiers, 0);
  g_hash_table_remove_all (self->modifier_keys);

  new_layout = g_object_new (CLUTTER_TYPE_ACTOR,
                             "layout-manager", clutter_bin_layout_new (),
                             "x-expand", TRUE,
                             "y-expand", TRUE,
                             NULL);
  layers = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  levels = json_object_get_array_member (json_node_get_object (model), "levels");
  for (guint i = 0; levels && i < json_array_get_length (levels); i++)
    {
      JsonObject *level = json_array_get_object_element (levels, i);
      JsonArray *rows = json_object_get_array_member (level, "rows");
      ShellOskKeyContainer *container = osk_key_container_new ();
      const char *name = json_get_string (level, "level");

      for (guint r = 0; rows && r < json_array_get_length (rows); r++)
        {
          osk_key_container_append_row (container);
          keyboard_add_row_keys (self, json_array_get_array_element (rows, r), container);
        }

      if (name)
        g_hash_table_insert (layers, g_strdup (name), container);
      clutter_actor_add_child (new_layout, CLUTTER_ACTOR (container));
      clutter_actor_hide (CLUTTER_ACTOR (container));
    }

  clutter_actor_add_child (self->aspect_container, new_layout);
  g_clear_pointer (&self->current_layout, clutter_actor_destroy);
  self->current_layout = new_layout;
  g_clear_pointer (&self->layers, g_hash_table_unref);
  self->layers = layers;
}

static void
keyboard_update_keys (ShellOskKeyboard *self)
{
  keyboard_update_layout (self);
  keyboard_set_active_level (self, "default");
}

static void
on_language_activated (ClutterEvent *event,
                       gpointer      user_data)
{
  shell_input_source_activate (user_data, TRUE);
}

static void
keyboard_popup_language_menu (ShellOskKeyboard *self,
                              ClutterActor     *key_actor)
{
  ShellInputSourceManager *manager = shell_input_source_manager_get_default ();
  ShellInputSource *current = shell_input_source_manager_get_current_source (manager);
  g_autoptr (GList) sources = shell_input_source_manager_get_input_sources (manager);
  ShellPopupMenuItem *item;

  popup_menu_free (&self->language_popup);
  self->language_popup = osk_popup_new (key_actor, ST_SIDE_BOTTOM);

  for (GList *l = sources; l; l = l->next)
    {
      ShellInputSource *source = l->data;

      item = shell_popup_menu_base_add_action (self->language_popup,
                                               shell_input_source_get_display_name (source),
                                               on_language_activated,
                                               g_object_ref (source), g_object_unref);
      st_widget_set_can_focus (ST_WIDGET (item), FALSE);
      shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                               source == current
                                               ? SHELL_POPUP_ORNAMENT_DOT
                                               : SHELL_POPUP_ORNAMENT_NO_DOT);
    }

  shell_popup_menu_base_add_menu_item (self->language_popup,
                                       G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  item = shell_popup_menu_base_add_settings_action (self->language_popup,
                                                    _("Keyboard Settings"),
                                                    "nitronic-keyboard-panel.desktop");
  st_widget_set_can_focus (ST_WIDGET (item), FALSE);

  shell_layout_manager_add_top_chrome (shell_layout_manager_get_default (),
                                       shell_popup_menu_base_get_actor (self->language_popup),
                                       SHELL_CHROME_NONE);
  shell_popup_menu_base_open (self->language_popup, SHELL_POPUP_ANIMATION_FULL);
}

/* Showing and hiding */

static void
keyboard_relayout (ShellOskKeyboard *self)
{
  ShellLayoutMonitor *monitor = shell_layout_manager_get_keyboard_monitor (shell_layout_manager_get_default ());
  float min_height, height;
  int mw, mh;

  if (!monitor)
    return;

  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self), -1, &min_height, NULL);

  mw = shell_layout_monitor_get_width (monitor);
  mh = shell_layout_monitor_get_height (monitor);
  clutter_actor_set_width (CLUTTER_ACTOR (self), mw);

  height = mw > mh ? mh / 3.0f : mh / 4.0f;
  height = CLAMP (height, min_height, mh / 2.0f);
  clutter_actor_set_height (CLUTTER_ACTOR (self), height);
}

static void
clear_show_idle (ShellOskKeyboard *self)
{
  g_clear_handle_id (&self->show_idle_id, g_source_remove);
}

static void
on_keyboard_box_height (ShellOskKeyboard *self)
{
  clutter_actor_set_translation (CLUTTER_ACTOR (self), 0,
                                 -clutter_actor_get_height (CLUTTER_ACTOR (self)), 0);
}

static void
on_show_complete (ClutterActor *actor,
                  gboolean      finished,
                  gpointer      user_data)
{
  ShellOskKeyboard *self = OSK_KEYBOARD (actor);

  if (!finished)
    return;

  g_clear_signal_handler (&self->keyboard_height_notify_id, keyboard_box ());
  self->keyboard_height_notify_id =
    g_signal_connect_swapped (keyboard_box (), "notify::height",
                              G_CALLBACK (on_keyboard_box_height), self);
}

static void
on_hide_complete (ClutterActor *actor,
                  gboolean      finished,
                  gpointer      user_data)
{
  if (!finished)
    return;

  clutter_actor_hide (keyboard_box ());
  meta_compositor_enable_unredirect (shell_global_get_compositor (shell_global_get ()));
}

typedef struct
{
  GWeakRef keyboard;
  MetaWindow *window;
  gulong unmanaged_id;
  gboolean unmanaged;
  float final_y;
} WindowSlide;

static void
on_slide_window_unmanaged (MetaWindow  *window,
                           WindowSlide *slide)
{
  slide->unmanaged = TRUE;
}

static void
window_slide_complete (ShellOskKeyboard *self,
                       MetaWindow       *window,
                       float            final_y)
{
  MtkRectangle frame, buffer;

  /* Synchronize the window position again */
  meta_window_get_frame_rect (window, &frame);
  meta_window_get_buffer_rect (window, &buffer);
  final_y += frame.y - buffer.y;

  self->ignore_window_moved = TRUE;
  meta_window_move_frame (window, TRUE, frame.x, (int) final_y);
  self->ignore_window_moved = FALSE;
}

static void
on_window_slide_stopped (ClutterActor *actor,
                         gboolean      finished,
                         gpointer      user_data)
{
  WindowSlide *slide = user_data;
  g_autoptr (ShellOskKeyboard) self = g_weak_ref_get (&slide->keyboard);

  g_clear_signal_handler (&slide->unmanaged_id, slide->window);

  if (!slide->unmanaged)
    {
      clutter_actor_set_y (actor, slide->final_y);
      if (self)
        window_slide_complete (self, slide->window, slide->final_y);
    }

  g_weak_ref_clear (&slide->keyboard);
  g_object_unref (slide->window);
  g_free (slide);
}

static void
keyboard_animate_window (ShellOskKeyboard *self,
                         MetaWindow       *window,
                         gboolean         show)
{
  ClutterActor *window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  WindowSlide *slide;

  if (!window_actor)
    return;

  slide = g_new0 (WindowSlide, 1);
  g_weak_ref_init (&slide->keyboard, self);
  slide->window = g_object_ref (window);
  slide->final_y = show
    ? self->focus_window_start_y - clutter_actor_get_height (keyboard_box ())
    : self->focus_window_start_y;
  slide->unmanaged_id = g_signal_connect (window, "unmanaged",
                                          G_CALLBACK (on_slide_window_unmanaged), slide);

  shell_ease_float (window_actor, "y", slide->final_y, KEYBOARD_ANIMATION_TIME,
                    CLUTTER_EASE_OUT_QUAD, on_window_slide_stopped, slide);
}

static void
keyboard_animate_show (ShellOskKeyboard *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  meta_compositor_disable_unredirect (shell_global_get_compositor (shell_global_get ()));

  if (self->focus_window)
    keyboard_animate_window (self, self->focus_window, TRUE);

  clutter_actor_show (keyboard_box ());
  shell_ease_float (actor, "translation-y", -clutter_actor_get_height (actor),
                    KEYBOARD_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    on_show_complete, NULL);
  shell_ease_opacity (actor, 255, KEYBOARD_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      NULL, NULL);

  self->keyboard_visible = TRUE;
  g_signal_emit (self, keyboard_signals[KEYBOARD_VISIBILITY_CHANGED], 0);
}

static void
keyboard_animate_hide (ShellOskKeyboard *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (self->focus_window)
    keyboard_animate_window (self, self->focus_window, FALSE);

  g_clear_signal_handler (&self->keyboard_height_notify_id, keyboard_box ());

  shell_ease_float (actor, "translation-y", 0, KEYBOARD_ANIMATION_TIME,
                    CLUTTER_EASE_IN_QUAD, on_hide_complete, NULL);
  shell_ease_opacity (actor, 0, KEYBOARD_ANIMATION_TIME, CLUTTER_EASE_IN_QUAD,
                      NULL, NULL);

  self->keyboard_visible = FALSE;
  g_signal_emit (self, keyboard_signals[KEYBOARD_VISIBILITY_CHANGED], 0);
}

static void
clear_rest_timer (ShellOskKeyboard *self)
{
  g_clear_handle_id (&self->keyboard_resting_id, g_source_remove);
}

static void
keyboard_really_open (ShellOskKeyboard *self)
{
  if (!self->keyboard_requested)
    return;

  keyboard_relayout (self);
  keyboard_animate_show (self);
  keyboard_set_emoji_active (self, FALSE);
}

static void
on_open_rest_timeout (gpointer user_data)
{
  ShellOskKeyboard *self = user_data;

  self->keyboard_resting_id = 0;
  keyboard_really_open (self);
}

static void
keyboard_open (ShellOskKeyboard *self,
               gboolean         immediate)
{
  clear_show_idle (self);
  self->keyboard_requested = TRUE;

  if (self->keyboard_visible)
    {
      keyboard_relayout (self);
      return;
    }

  keyboard_set_osk_completion (self, TRUE);
  clear_rest_timer (self);

  if (immediate)
    {
      keyboard_really_open (self);
      return;
    }

  self->keyboard_resting_id =
    g_timeout_add_once (KEYBOARD_REST_TIME, on_open_rest_timeout, self);
  g_source_set_name_by_id (self->keyboard_resting_id, "[nitronic-shell] keyboard open rest");
}

static void
keyboard_really_close (ShellOskKeyboard *self)
{
  if (self->keyboard_requested)
    return;

  keyboard_animate_hide (self);
  keyboard_set_cursor_location (self, NULL, 0, 0, 0, 0);
  disable_all_modifiers (self);
}

static void
on_close_rest_timeout (gpointer user_data)
{
  ShellOskKeyboard *self = user_data;

  self->keyboard_resting_id = 0;
  keyboard_really_close (self);
}

static void
keyboard_close (ShellOskKeyboard *self,
                gboolean         immediate)
{
  clear_show_idle (self);
  self->keyboard_requested = FALSE;

  if (!self->keyboard_visible)
    return;

  keyboard_set_osk_completion (self, FALSE);
  clear_rest_timer (self);

  if (immediate)
    {
      keyboard_really_close (self);
      return;
    }

  self->keyboard_resting_id =
    g_timeout_add_once (KEYBOARD_REST_TIME, on_close_rest_timeout, self);
  g_source_set_name_by_id (self->keyboard_resting_id, "[nitronic-shell] keyboard close rest");
}

static void
keyboard_gesture_progress (ShellOskKeyboard *self,
                           float            delta)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  float height = clutter_actor_get_height (actor);
  float progress;
  ClutterActor *window_actor;

  if (height <= 0)
    return;

  self->gesture_in_progress = TRUE;
  clutter_actor_show (keyboard_box ());
  progress = MIN (delta, height) / height;
  clutter_actor_set_translation (actor, 0, -height * progress, 0);
  clutter_actor_set_opacity (actor, (guint8) (255 * progress));

  window_actor = self->focus_window
    ? CLUTTER_ACTOR (meta_window_get_compositor_private (self->focus_window)) : NULL;
  if (window_actor)
    clutter_actor_set_y (window_actor, self->focus_window_start_y - height * progress);
}

static void
keyboard_gesture_activate (ShellOskKeyboard *self)
{
  keyboard_open (self, TRUE);
  self->gesture_in_progress = FALSE;
}

static void
keyboard_gesture_cancel (ShellOskKeyboard *self)
{
  if (self->gesture_in_progress)
    keyboard_animate_hide (self);
  self->gesture_in_progress = FALSE;
}

/* Following the text cursor and its window */

static void
keyboard_set_focus_window (ShellOskKeyboard *self,
                           MetaWindow       *window)
{
  ClutterActor *window_actor;

  if (self->focus_window == window)
    return;

  if (self->keyboard_visible && self->focus_window)
    keyboard_animate_window (self, self->focus_window, FALSE);

  window_actor = window ? CLUTTER_ACTOR (meta_window_get_compositor_private (window)) : NULL;
  if (window_actor)
    {
      clutter_actor_remove_transition (window_actor, "y");
      self->focus_window_start_y = clutter_actor_get_y (window_actor);
    }

  if (self->keyboard_visible && window)
    keyboard_animate_window (self, window, TRUE);

  if (self->focus_window)
    g_object_remove_weak_pointer (G_OBJECT (self->focus_window),
                                  (gpointer *) &self->focus_window);
  self->focus_window = window;
  if (window)
    g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &self->focus_window);
}

static void
keyboard_set_cursor_location (ShellOskKeyboard *self,
                              MetaWindow       *window,
                              float            x,
                              float            y,
                              float            w,
                              float            h)
{
  ShellLayoutMonitor *monitor = shell_layout_manager_get_keyboard_monitor (shell_layout_manager_get_default ());
  float keyboard_height, keyboard_y1;

  if (!window || !monitor)
    {
      keyboard_set_focus_window (self, NULL);
      return;
    }

  keyboard_height = clutter_actor_get_height (keyboard_box ());
  keyboard_y1 = (shell_layout_monitor_get_y (monitor) +
                 shell_layout_monitor_get_height (monitor)) - keyboard_height;

  if (self->focus_window == window)
    {
      if (y + h + keyboard_height < keyboard_y1)
        keyboard_set_focus_window (self, NULL);
      return;
    }

  keyboard_set_focus_window (self, y + h >= keyboard_y1 ? window : NULL);
}

static void
keyboard_on_focus_window_moving (ShellOskKeyboard *self)
{
  if (self->ignore_window_moved)
    return;

  if (self->current_window == self->focus_window)
    {
      /* Let go of the window instead of moving it while the user grabs it */
      if (self->focus_window)
        g_object_remove_weak_pointer (G_OBJECT (self->focus_window),
                                      (gpointer *) &self->focus_window);
      self->focus_window = NULL;
    }

  keyboard_close (self, TRUE);
}

static void
on_window_position_changed (MetaWindow       *window,
                            ShellOskKeyboard *self)
{
  keyboard_on_focus_window_moving (self);
}

static void
tracker_set_current_window (ShellOskKeyboard *self,
                            MetaWindow       *window)
{
  if (self->current_window)
    {
      g_signal_handlers_disconnect_by_data (self->current_window, self);
      g_object_remove_weak_pointer (G_OBJECT (self->current_window),
                                    (gpointer *) &self->current_window);
    }

  self->current_window = window;

  if (window)
    {
      g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &self->current_window);
      g_signal_connect (window, "position-changed",
                        G_CALLBACK (on_window_position_changed), self);
    }
}

static void
on_focus_window_changed (MetaDisplay      *display,
                         GParamSpec       *pspec,
                         ShellOskKeyboard *self)
{
  tracker_set_current_window (self, meta_display_get_focus_window (display));
}

static void
on_grab_op_begin (MetaDisplay      *display,
                  MetaWindow       *window,
                  MetaGrabOp       op,
                  gpointer         sprite,
                  ShellOskKeyboard *self)
{
  if (window == self->current_window &&
      (op == META_GRAB_OP_MOVING || op == META_GRAB_OP_KEYBOARD_MOVING))
    keyboard_on_focus_window_moving (self);
}

static void
tracker_set_current_rect (ShellOskKeyboard *self,
                          graphene_rect_t  *rect)
{
  /* Some clients give 0-sized rects */
  if (rect->size.width <= 0)
    rect->size.width = 1;
  if (rect->size.height <= 0)
    rect->size.height = 1;

  if (self->current_window)
    {
      MtkRectangle frame;
      graphene_rect_t frame_rect;

      meta_window_get_frame_rect (self->current_window, &frame);
      graphene_rect_init (&frame_rect, frame.x, frame.y, frame.width, frame.height);
      if (!graphene_rect_intersection (&frame_rect, rect, NULL))
        return;
    }

  if (self->have_rect && graphene_rect_equal (&self->rect, rect))
    return;

  self->rect = *rect;
  self->have_rect = TRUE;

  keyboard_set_cursor_location (self, self->current_window,
                                rect->origin.x, rect->origin.y,
                                rect->size.width, rect->size.height);
  keyboard_update_level_from_hints (self, TRUE);
}

static void
on_im_cursor_location_changed (ClutterInputMethod *im,
                               graphene_rect_t    *rect,
                               ShellOskKeyboard   *self)
{
  graphene_rect_t r = *rect;

  tracker_set_current_rect (self, &r);
}

static void
on_ibus_cursor_location (ShellIBusManager *manager,
                         int              x,
                         int              y,
                         int              width,
                         int              height,
                         ShellOskKeyboard *self)
{
  ShellInputMethod *im = get_input_method ();
  graphene_rect_t rect;

  /* For X11 clients only */
  if (im && im->current_focus)
    return;

  graphene_rect_init (&rect, x, y, width, height);
  tracker_set_current_rect (self, &rect);
}

/* Reacting to the text field */

static void
on_key_focus_changed (ClutterStage     *stage,
                      GParamSpec       *pspec,
                      ShellOskKeyboard *self);

static void
on_show_idle (gpointer user_data)
{
  ShellOskKeyboard *self = user_data;

  self->show_idle_id = 0;
  keyboard_open (self, FALSE);
}

static void
on_key_focus_changed (ClutterStage     *stage,
                      GParamSpec       *pspec,
                      ShellOskKeyboard *self)
{
  ClutterActor *focus = clutter_stage_get_key_focus (stage);
  gboolean were_focused = self->focus_in_extended_keys;

  /* Keys in a popup of variants take focus when clicked, ignore that */
  self->focus_in_extended_keys =
    focus && g_object_get_data (G_OBJECT (focus), EXTENDED_KEY_DATA) != NULL;
  if (self->focus_in_extended_keys || were_focused)
    return;

  if (!CLUTTER_IS_TEXT (focus))
    {
      keyboard_close (self, FALSE);
      return;
    }

  if (!self->show_idle_id)
    {
      self->show_idle_id = g_idle_add_once (on_show_idle, self);
      g_source_set_name_by_id (self->show_idle_id, "[nitronic-shell] keyboard open");
    }
}

static void
on_sources_changed (ShellOskKeyboard *self)
{
  keyboard_update_keys (self);
}

static void
on_purpose_changed (ClutterInputMethod *im,
                    GParamSpec         *pspec,
                    ShellOskKeyboard   *self)
{
  ClutterInputContentPurpose purpose;

  g_object_get (im, "content-purpose", &purpose, NULL);
  self->purpose = purpose;
  keyboard_update_keys (self);
}

static void
on_content_hints_changed (ClutterInputMethod *im,
                          GParamSpec         *pspec,
                          ShellOskKeyboard   *self)
{
  ClutterInputContentHintFlags hints;

  g_object_get (im, "content-hints", &hints, NULL);
  self->content_hints = hints;

  if (keyboard_is_visible (self) && (hints & CLUTTER_INPUT_CONTENT_HINT_INHIBIT_OSK))
    keyboard_close (self, FALSE);
  else if (should_show_emoji (self) != self->emoji_visible)
    keyboard_update_keys (self);
  else
    keyboard_update_level_from_hints (self, FALSE);
}

static void
on_input_panel_state (ClutterInputMethod     *im,
                      ClutterInputPanelState state,
                      ShellOskKeyboard       *self)
{
  gboolean enabled;

  switch (state)
    {
    case CLUTTER_INPUT_PANEL_STATE_OFF:
      enabled = FALSE;
      break;
    case CLUTTER_INPUT_PANEL_STATE_ON:
      enabled = TRUE;
      break;
    case CLUTTER_INPUT_PANEL_STATE_TOGGLE:
      enabled = !self->keyboard_visible;
      break;
    default:
      return;
    }

  if (self->content_hints & CLUTTER_INPUT_CONTENT_HINT_INHIBIT_OSK)
    enabled = FALSE;

  if (enabled)
    keyboard_open (self, FALSE);
  else
    keyboard_close (self, TRUE);
}

static void
on_monitors_changed (ShellOskKeyboard *self)
{
  keyboard_relayout (self);
}

static void
keyboard_reset_suggestions (ShellOskKeyboard *self)
{
  if (self->suggestions)
    clutter_actor_destroy_all_children (self->suggestions);
}

static void
keyboard_set_suggestions_visible (ShellOskKeyboard *self,
                                  gboolean         visible)
{
  ClutterActor *child;

  if (!self->suggestions)
    return;

  for (child = clutter_actor_get_first_child (self->suggestions); child;
       child = clutter_actor_get_next_sibling (child))
    shell_actor_set_visible (child, visible);
}

static void
on_suggestion_clicked (StButton *button,
                       int       clicked_button,
                       gpointer  user_data)
{
  shell_ibus_manager_candidate_clicked (shell_ibus_manager_get_default (),
                                        GPOINTER_TO_UINT (user_data));
}

static void
keyboard_add_suggestion (ShellOskKeyboard *self,
                         const char       *text,
                         guint            index)
{
  ClutterActor *button;

  if (!self->suggestions)
    return;

  button = CLUTTER_ACTOR (st_button_new_with_label (text));
  g_signal_connect (button, "clicked", G_CALLBACK (on_suggestion_clicked),
                    GUINT_TO_POINTER (index));
  clutter_actor_add_child (self->suggestions, button);
  clutter_actor_show (self->suggestions);
}

static void
osk_keyboard_destroy (ClutterActor *actor)
{
  ShellOskKeyboard *self = OSK_KEYBOARD (actor);
  ShellInputMethod *im = get_input_method ();
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  if (self->virtual_device)
    {
      g_signal_handlers_disconnect_by_data (display, self);
      g_signal_handlers_disconnect_by_data (shell_global_get_stage (shell_global_get ()), self);
      g_signal_handlers_disconnect_by_data (shell_ibus_manager_get_default (), self);
      g_signal_handlers_disconnect_by_data (shell_input_source_manager_get_default (), self);
      g_signal_handlers_disconnect_by_data (shell_layout_manager_get_default (), self);
      if (im)
        g_signal_handlers_disconnect_by_data (im, self);
      self->surrounding_text_id = 0;
      self->surrounding_update_id = 0;
      g_clear_signal_handler (&self->keyboard_height_notify_id, keyboard_box ());
      tracker_set_current_window (self, NULL);
      keyboard_set_focus_window (self, NULL);

      clear_show_idle (self);
      clear_rest_timer (self);
      g_clear_handle_id (&self->surrounding_update_timeout_id, g_source_remove);

      keyboard_set_osk_completion (self, FALSE);

      /* Release keys the virtual device pressed right away */
      g_object_run_dispose (G_OBJECT (self->virtual_device));
      g_clear_object (&self->virtual_device);

      shell_layout_manager_untrack_chrome (shell_layout_manager_get_default (), actor);
      if (clutter_actor_get_parent (actor) == keyboard_box ())
        clutter_actor_remove_child (keyboard_box (), actor);
      clutter_actor_hide (keyboard_box ());

      popup_menu_free (&self->language_popup);
    }

  CLUTTER_ACTOR_CLASS (osk_keyboard_parent_class)->destroy (actor);
}

static void
osk_keyboard_finalize (GObject *object)
{
  ShellOskKeyboard *self = OSK_KEYBOARD (object);

  g_array_unref (self->modifiers);
  g_hash_table_unref (self->modifier_keys);
  g_clear_pointer (&self->layers, g_hash_table_unref);
  g_free (self->pending_text);

  G_OBJECT_CLASS (osk_keyboard_parent_class)->finalize (object);
}

static void
osk_keyboard_class_init (ShellOskKeyboardClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = osk_keyboard_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = osk_keyboard_destroy;

  keyboard_signals[KEYBOARD_VISIBILITY_CHANGED] =
    g_signal_new ("visibility-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
osk_keyboard_init (ShellOskKeyboard *self)
{
  self->modifiers = g_array_new (FALSE, FALSE, sizeof (guint));
  self->modifier_keys = g_hash_table_new_full (NULL, NULL, NULL,
                                               (GDestroyNotify) g_ptr_array_unref);
}

static ShellOskKeyboard *
osk_keyboard_new (void)
{
  ShellOskKeyboard *self;
  ShellInputMethod *im = get_input_method ();
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ShellInputSourceManager *sources = shell_input_source_manager_get_default ();
  ShellIBusManager *ibus = shell_ibus_manager_get_default ();

  /* Layouts are defined left to right, so keep them from flipping in RTL
   * locales */
  self = g_object_new (OSK_TYPE_KEYBOARD,
                       "name", "keyboard",
                       "reactive", TRUE,
                       "text-direction", CLUTTER_TEXT_DIRECTION_LTR,
                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                       NULL);

  g_signal_connect (display, "notify::focus-window", G_CALLBACK (on_focus_window_changed), self);
  g_signal_connect (display, "grab-op-begin", G_CALLBACK (on_grab_op_begin), self);
  tracker_set_current_window (self, meta_display_get_focus_window (display));

  if (im)
    g_signal_connect (im, "cursor-location-changed",
                      G_CALLBACK (on_im_cursor_location_changed), self);
  g_signal_connect (ibus, "set-cursor-location", G_CALLBACK (on_ibus_cursor_location), self);

  g_signal_connect_swapped (shell_layout_manager_get_default (), "monitors-changed",
                            G_CALLBACK (on_monitors_changed), self);

  /* Set up the keyboard */
  clutter_actor_add_child (keyboard_box (), CLUTTER_ACTOR (self));
  shell_layout_manager_track_chrome (shell_layout_manager_get_default (), CLUTTER_ACTOR (self));

  self->virtual_device = clutter_seat_create_virtual_device (get_seat (),
                                                             CLUTTER_KEYBOARD_DEVICE);
  if (im)
    {
      ClutterInputContentPurpose purpose;

      g_object_get (im, "content-purpose", &purpose, NULL);
      self->purpose = purpose;
    }

  self->suggestions = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "word-suggestions",
                                    "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->suggestions);

  self->aspect_container = aspect_container_new (FALSE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->aspect_container);

  self->emoji_selection = osk_emoji_selection_new (self);
  clutter_actor_hide (CLUTTER_ACTOR (self->emoji_selection));
  clutter_actor_add_child (self->aspect_container, CLUTTER_ACTOR (self->emoji_selection));

  keyboard_update_keys (self);

  g_signal_connect_swapped (sources, "current-source-changed",
                            G_CALLBACK (on_sources_changed), self);
  g_signal_connect_swapped (sources, "sources-changed",
                            G_CALLBACK (on_sources_changed), self);
  if (im)
    {
      g_signal_connect (im, "notify::content-purpose", G_CALLBACK (on_purpose_changed), self);
      g_signal_connect (im, "notify::content-hints", G_CALLBACK (on_content_hints_changed), self);
      g_signal_connect (im, "input-panel-state", G_CALLBACK (on_input_panel_state), self);
    }
  g_signal_connect (shell_global_get_stage (shell_global_get ()), "notify::key-focus",
                    G_CALLBACK (on_key_focus_changed), self);

  keyboard_relayout (self);

  return self;
}

/* Keyboard manager: creates the keyboard when it is wanted */

struct _ShellKeyboardManager
{
  GObject parent_instance;

  ShellOskKeyboard *keyboard;
  GSettings *a11y_settings;
  ClutterSeat *seat;
  ClutterInputDevice *last_device;
  ClutterAction *bottom_drag_gesture;
};

enum
{
  MANAGER_PROP_0,
  MANAGER_PROP_VISIBLE,
  MANAGER_N_PROPS
};

static GParamSpec *manager_props[MANAGER_N_PROPS];

enum
{
  MANAGER_VISIBILITY_CHANGED,
  MANAGER_N_SIGNALS
};

static guint manager_signals[MANAGER_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellKeyboardManager, shell_keyboard_manager, G_TYPE_OBJECT)

static gboolean
keyboard_manager_is_visible (void)
{
  return the_keyboard_manager && shell_keyboard_manager_get_visible (the_keyboard_manager);
}

static void
on_keyboard_visibility (ShellOskKeyboard     *keyboard,
                        ShellKeyboardManager *self)
{
  gboolean visible = keyboard_is_visible (keyboard);

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->bottom_drag_gesture), !visible);
  shell_ibus_manager_set_keyboard_visible (shell_ibus_manager_get_default (), visible);

  g_signal_emit (self, manager_signals[MANAGER_VISIBILITY_CHANGED], 0);
  g_object_notify_by_pspec (G_OBJECT (self), manager_props[MANAGER_PROP_VISIBLE]);
}

static void
manager_sync_enabled (ShellKeyboardManager *self)
{
  gboolean enabled = g_settings_get_boolean (self->a11y_settings, SHOW_KEYBOARD);

  if (clutter_seat_get_touch_mode (self->seat) && self->last_device &&
      clutter_input_device_get_device_type (self->last_device) == CLUTTER_TOUCHSCREEN_DEVICE)
    enabled = TRUE;

  if (enabled && !self->keyboard)
    {
      self->keyboard = osk_keyboard_new ();
      g_signal_connect (self->keyboard, "visibility-changed",
                        G_CALLBACK (on_keyboard_visibility), self);
    }
  else if (!enabled && self->keyboard)
    {
      gboolean was_visible = keyboard_is_visible (self->keyboard);

      keyboard_set_cursor_location (self->keyboard, NULL, 0, 0, 0, 0);
      clutter_actor_destroy (CLUTTER_ACTOR (self->keyboard));
      self->keyboard = NULL;
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->bottom_drag_gesture), TRUE);
      shell_ibus_manager_set_keyboard_visible (shell_ibus_manager_get_default (), FALSE);

      if (was_visible)
        {
          g_signal_emit (self, manager_signals[MANAGER_VISIBILITY_CHANGED], 0);
          g_object_notify_by_pspec (G_OBJECT (self), manager_props[MANAGER_PROP_VISIBLE]);
        }
    }
}

static void
on_last_device_changed (MetaBackend          *backend,
                        ClutterInputDevice   *device,
                        ShellKeyboardManager *self)
{
  if (!device || clutter_input_device_get_device_type (device) == CLUTTER_KEYBOARD_DEVICE)
    return;

  g_set_object (&self->last_device, device);
  manager_sync_enabled (self);
}

static gboolean
on_drag_may_recognize (ClutterGesture       *gesture,
                       ShellKeyboardManager *self)
{
  ShellActionMode allowed = SHELL_ACTION_MODE_ALL & ~SHELL_ACTION_MODE_LOCK_SCREEN;

  return (allowed & shell_global_get_action_mode (shell_global_get ())) != 0;
}

static void
on_drag_progress (ShellEdgeDragGesture *gesture,
                  float                 progress,
                  ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_gesture_progress (self->keyboard, progress);
}

static void
on_drag_end (ClutterGesture       *gesture,
             ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_gesture_activate (self->keyboard);
}

static void
on_drag_cancel (ClutterGesture       *gesture,
                ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_gesture_cancel (self->keyboard);
}

static void
on_suggestions_reset (ShellIBusManager     *manager,
                      ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_reset_suggestions (self->keyboard);
}

static void
on_suggestions_visible (ShellIBusManager     *manager,
                        gboolean              visible,
                        ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_set_suggestions_visible (self->keyboard, visible);
}

static void
on_suggestion_added (ShellIBusManager     *manager,
                     const char           *text,
                     guint                 index,
                     ShellKeyboardManager *self)
{
  if (self->keyboard)
    keyboard_add_suggestion (self->keyboard, text, index);
}

/**
 * shell_keyboard_manager_get_default:
 *
 * Returns: (transfer none): the on-screen keyboard manager
 */
ShellKeyboardManager *
shell_keyboard_manager_get_default (void)
{
  if (!the_keyboard_manager)
    the_keyboard_manager = g_object_new (SHELL_TYPE_KEYBOARD_MANAGER, NULL);

  return the_keyboard_manager;
}

/**
 * shell_keyboard_manager_get_visible:
 * @self: a #ShellKeyboardManager
 *
 * Returns: whether the on-screen keyboard is shown
 */
gboolean
shell_keyboard_manager_get_visible (ShellKeyboardManager *self)
{
  g_return_val_if_fail (SHELL_IS_KEYBOARD_MANAGER (self), FALSE);

  return self->keyboard && keyboard_is_visible (self->keyboard);
}

static void
shell_keyboard_manager_get_property (GObject    *object,
                                     guint       prop_id,
                                     GValue     *value,
                                     GParamSpec *pspec)
{
  switch (prop_id)
    {
    case MANAGER_PROP_VISIBLE:
      g_value_set_boolean (value,
                           shell_keyboard_manager_get_visible (SHELL_KEYBOARD_MANAGER (object)));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_keyboard_manager_class_init (ShellKeyboardManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_keyboard_manager_get_property;

  manager_props[MANAGER_PROP_VISIBLE] =
    g_param_spec_boolean ("visible", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, MANAGER_N_PROPS, manager_props);

  manager_signals[MANAGER_VISIBILITY_CHANGED] =
    g_signal_new ("visibility-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_keyboard_manager_init (ShellKeyboardManager *self)
{
  ShellGlobal *global = shell_global_get ();
  ShellIBusManager *ibus = shell_ibus_manager_get_default ();

  self->a11y_settings = g_settings_new (A11Y_APPLICATIONS_SCHEMA);
  g_signal_connect_swapped (self->a11y_settings, "changed",
                            G_CALLBACK (manager_sync_enabled), self);

  self->seat = get_seat ();
  g_signal_connect_swapped (self->seat, "notify::touch-mode",
                            G_CALLBACK (manager_sync_enabled), self);

  g_signal_connect (shell_global_get_backend (global), "last-device-changed",
                    G_CALLBACK (on_last_device_changed), self);

  self->bottom_drag_gesture = g_object_new (SHELL_TYPE_EDGE_DRAG_GESTURE,
                                            "name", "OSK show bottom drag",
                                            "side", ST_SIDE_BOTTOM,
                                            NULL);
  g_signal_connect (self->bottom_drag_gesture, "may-recognize",
                    G_CALLBACK (on_drag_may_recognize), self);
  g_signal_connect (self->bottom_drag_gesture, "progress", G_CALLBACK (on_drag_progress), self);
  g_signal_connect (self->bottom_drag_gesture, "end", G_CALLBACK (on_drag_end), self);
  g_signal_connect (self->bottom_drag_gesture, "cancel", G_CALLBACK (on_drag_cancel), self);
  clutter_actor_add_action (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())), self->bottom_drag_gesture);

  /* The IBus candidates show as suggestions while the keyboard is up */
  g_signal_connect (ibus, "suggestions-reset", G_CALLBACK (on_suggestions_reset), self);
  g_signal_connect (ibus, "suggestions-visible", G_CALLBACK (on_suggestions_visible), self);
  g_signal_connect (ibus, "suggestion-added", G_CALLBACK (on_suggestion_added), self);

  /* the_keyboard_manager must be set before the keyboard exists, the input
   * method asks it for the visibility */
  the_keyboard_manager = self;
  manager_sync_enabled (self);
}
