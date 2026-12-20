/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellAuthPrompt: the password (or PIN, choice list, web login, ...)
 * prompt of the login and unlock screens, driving a ShellUserVerifier.
 * When the parental controls' screen time limit is reached it shows a
 * shield instead. Replaces js/gdm/authPrompt.js.
 */

#include "config.h"

#include <atk/atk.h>
#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>

#include "shell-auth-prompt.h"
#include "shell-ease.h"
#include "shell-entry-menu.h"
#include "shell-global.h"
#include "shell-spinner.h"
#include "shell-user-widgets.h"
#include "shell-util.h"

#define DEFAULT_BUTTON_WELL_ICON_SIZE 16
#define DEFAULT_BUTTON_WELL_ANIMATION_TIME 300
#define MESSAGE_FADE_OUT_ANIMATION_TIME 500

/* The shield shown instead of the prompt once screen time is up */

#define SHELL_TYPE_PARENTAL_CONTROLS_SHIELD (shell_parental_controls_shield_get_type ())
G_DECLARE_FINAL_TYPE (ShellParentalControlsShield, shell_parental_controls_shield,
                      SHELL, PARENTAL_CONTROLS_SHIELD, StBoxLayout)

struct _ShellParentalControlsShield
{
  StBoxLayout parent_instance;
  GDBusProxy *timer_child;
  GCancellable *cancellable;
  char *cookie;
  gboolean requesting;
};

G_DEFINE_FINAL_TYPE (ShellParentalControlsShield, shell_parental_controls_shield, ST_TYPE_BOX_LAYOUT)

static void
on_timer_signal (GDBusProxy                  *proxy,
                 const char                  *sender,
                 const char                  *signal_name,
                 GVariant                    *parameters,
                 ShellParentalControlsShield *self)
{
  const char *cookie;

  if (!g_str_equal (signal_name, "ExtensionResponse") || !self->cookie)
    return;

  g_variant_get (parameters, "(b&o)", NULL, &cookie);
  if (g_str_equal (cookie, self->cookie))
    g_clear_pointer (&self->cookie, g_free);
}

static void
on_timer_proxy (GObject      *source,
                GAsyncResult *res,
                gpointer      data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  ShellParentalControlsShield *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Auth prompt: failed to get TimerChild proxy: %s", error->message);
      return;
    }

  self = data;
  self->timer_child = proxy;
  g_signal_connect (proxy, "g-signal", G_CALLBACK (on_timer_signal), self);
}

static void
on_extension_requested (GObject      *source,
                        GAsyncResult *res,
                        gpointer      data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  ShellParentalControlsShield *self;

  if (!ret && g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = data;
  self->requesting = FALSE;
  if (!ret)
    {
      g_warning ("Auth prompt: failed to obtain screen time extension: %s", error->message);
      return;
    }
  g_variant_get (ret, "(o)", &self->cookie);
}

static void
on_ignore_clicked (StButton                    *button,
                   int                          mouse_button,
                   ShellParentalControlsShield *self)
{
  if (self->cookie || self->requesting || !self->timer_child)
    return;

  self->requesting = TRUE;
  g_dbus_proxy_call (self->timer_child, "RequestExtension",
                     g_variant_new ("(sst@a{sv})", "login-session", "", (guint64) 0,
                                    g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0)),
                     G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION, -1,
                     self->cancellable, on_extension_requested, self);
}

static void
shell_parental_controls_shield_dispose (GObject *object)
{
  ShellParentalControlsShield *self = SHELL_PARENTAL_CONTROLS_SHIELD (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->timer_child)
    g_signal_handlers_disconnect_by_data (self->timer_child, self);
  g_clear_object (&self->timer_child);
  g_clear_pointer (&self->cookie, g_free);

  G_OBJECT_CLASS (shell_parental_controls_shield_parent_class)->dispose (object);
}

static void
shell_parental_controls_shield_class_init (ShellParentalControlsShieldClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_parental_controls_shield_dispose;
}

static void
shell_parental_controls_shield_init (ShellParentalControlsShield *self)
{
  ClutterActor *description, *ignore;

  self->cancellable = g_cancellable_new ();
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START_AT_CONSTRUCTION,
                            shell_util_lookup_dbus_interface ("org.freedesktop.MalcontentTimer1.Child"),
                            "org.freedesktop.MalcontentTimer1", "/org/freedesktop/MalcontentTimer1",
                            "org.freedesktop.MalcontentTimer1.Child", self->cancellable,
                            on_timer_proxy, self);

  clutter_actor_add_child (CLUTTER_ACTOR (self),
                           g_object_new (ST_TYPE_LABEL, "style-class", "parental-controls-shield-title",
                                         "text", _("Screen Time Limit Reached"), NULL));

  description = g_object_new (ST_TYPE_LABEL, "style-class", "parental-controls-shield-description",
                              "text", _("Daily limit for screen time on this device has been reached. Resume tomorrow."),
                              NULL);
  clutter_text_set_line_wrap (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (description))), TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), description);

  ignore = g_object_new (ST_TYPE_BUTTON, "style-class", "parental-controls-shield-button",
                         /* Translators: this is for ignoring a screen time limit for parental controls */
                         "label", _("Ignore"),
                         "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  g_signal_connect (ignore, "clicked", G_CALLBACK (on_ignore_clicked), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), ignore);
}

/* The prompt */

typedef enum
{
  PENDING_NONE,
  PENDING_ANSWER,
  PENDING_CHOICE,
  PENDING_BUTTON,
} PendingKind;

struct _ShellAuthPrompt
{
  StBoxLayout parent_instance;

  ShellAuthPromptStatus verification_status;
  guint prompt_step;

  GdmClient *client;
  ShellAuthPromptMode mode;
  ShellUserVerifier *verifier;
  int cancelled_retries;

  ClutterActor *user_well;
  ClutterActor *input_well;
  ClutterActor *main_content;
  ClutterActor *parental_shield;

  ClutterActor *main_box;
  ClutterActor *cancel_button;
  ShellAuthList *auth_list;
  ClutterActor *auth_list_title;
  ClutterActor *entry_area;
  ClutterActor *text_entry;
  ClutterActor *password_entry;
  ClutterActor *entry;
  ClutterActor *inactive_entry;
  ClutterActor *timed_login_indicator;
  ClutterActor *default_button_well;
  ClutterActor *default_button_well_actor;
  ClutterActor *next_button;
  ShellSpinner *spinner;
  ClutterActor *auth_button;
  ShellWebLoginDialog *web_login_dialog;
  ClutterActor *caps_lock_warning;
  ClutterActor *message;

  char *querying_service;
  PendingKind pending;
  char *pending_service;
  char *preemptive_answer;
  gboolean preemptive_input;
  guint timed_login_timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellAuthPrompt, shell_auth_prompt, ST_TYPE_BOX_LAYOUT)

enum { PROP_0, PROP_VERIFICATION_STATUS, PROP_PROMPT_STEP, N_PROPS };
static GParamSpec *props[N_PROPS];

enum
{
  CANCELLED,
  FAILED,
  NEXT,
  PROMPTED,
  MECHANISMS_CHANGED,
  RESET,
  VERIFICATION_COMPLETE,
  LOADING,
  N_SIGNALS
};
static guint signals[N_SIGNALS];

static void
set_verification_status (ShellAuthPrompt       *self,
                         ShellAuthPromptStatus  status)
{
  /* Every assignment notifies, as the login dialog re-checks its back
   * button on each */
  self->verification_status = status;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_VERIFICATION_STATUS]);
}

static void
set_prompt_step (ShellAuthPrompt *self,
                 int              step)
{
  step = MAX (step, 0);
  self->prompt_step = step;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_PROMPT_STEP]);
}

ShellAuthPromptStatus
shell_auth_prompt_get_verification_status (ShellAuthPrompt *self)
{
  return self->verification_status;
}

/**
 * shell_auth_prompt_get_cancel_button:
 * @self: the prompt
 *
 * Returns: (transfer none): the back button
 */
StWidget *
shell_auth_prompt_get_cancel_button (ShellAuthPrompt *self)
{
  return ST_WIDGET (self->cancel_button);
}

static ClutterText *
entry_text (ClutterActor *entry)
{
  return CLUTTER_TEXT (st_entry_get_clutter_text (ST_ENTRY (entry)));
}

static void
update_cancel_button (ShellAuthPrompt *self)
{
  gboolean visible;

  if (self->mode == SHELL_AUTH_PROMPT_UNLOCK_OR_LOG_IN)
    return;

  visible = self->prompt_step > 1;
  clutter_actor_set_opacity (self->cancel_button, visible ? 255 : 0);
  clutter_actor_set_reactive (self->cancel_button, visible);
}

static void
fade_in_element (ClutterActor *element)
{
  if (clutter_actor_is_visible (element))
    return;

  clutter_actor_set_opacity (element, 0);
  clutter_actor_show (element);
  shell_ease_opacity (element, 255, MESSAGE_FADE_OUT_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      NULL, NULL);
}

static void
fade_out_message (ShellAuthPrompt *self)
{
  if (clutter_actor_get_opacity (self->message) == 0)
    return;
  clutter_actor_remove_all_transitions (self->message);
  shell_ease_opacity (self->message, 0, MESSAGE_FADE_OUT_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      NULL, NULL);
}

/* Default button well: the next button or the spinner */

static void
on_well_actor_hidden (ClutterActor *actor,
                      gboolean      finished,
                      gpointer      data)
{
  ShellAuthPrompt *self = data;

  if (finished && actor == CLUTTER_ACTOR (self->spinner))
    shell_spinner_stop (self->spinner);
}

static void
set_actor_in_default_button_well (ShellAuthPrompt *self,
                                  ClutterActor    *actor,
                                  gboolean         animate)
{
  ClutterActor *old = self->default_button_well_actor;
  gboolean was_spinner = old == CLUTTER_ACTOR (self->spinner);

  if (!old && !actor)
    return;

  if (old)
    clutter_actor_remove_all_transitions (old);

  if (actor == CLUTTER_ACTOR (self->spinner))
    shell_spinner_play (self->spinner);

  if (!animate)
    {
      if (old)
        {
          clutter_actor_set_opacity (old, 0);
          if (was_spinner)
            shell_spinner_stop (self->spinner);
        }
      if (actor)
        clutter_actor_set_opacity (actor, 255);
      self->default_button_well_actor = actor;
      return;
    }

  if (old)
    {
      clutter_actor_set_opacity (old, 255);
      shell_ease_opacity (old, 0, DEFAULT_BUTTON_WELL_ANIMATION_TIME, CLUTTER_LINEAR,
                          on_well_actor_hidden, self);
    }
  if (actor)
    {
      g_auto (GValue) v = G_VALUE_INIT;

      clutter_actor_set_opacity (actor, 0);
      g_value_init (&v, G_TYPE_UINT);
      g_value_set_uint (&v, 255);
      shell_ease_property_full (actor, "opacity", &v, DEFAULT_BUTTON_WELL_ANIMATION_TIME,
                                old ? DEFAULT_BUTTON_WELL_ANIMATION_TIME : 0, FALSE,
                                CLUTTER_LINEAR, NULL, NULL);
    }
  self->default_button_well_actor = actor;
}

static void
start_spinning (ShellAuthPrompt *self,
                gboolean         animate)
{
  g_signal_emit (self, signals[LOADING], 0, TRUE);
  set_actor_in_default_button_well (self, CLUTTER_ACTOR (self->spinner), animate);
}

static void
stop_spinning (ShellAuthPrompt *self,
               gboolean         animate)
{
  g_signal_emit (self, signals[LOADING], 0, FALSE);
  set_actor_in_default_button_well (self, self->next_button, animate);

  if (shell_web_login_dialog_get_loading (self->web_login_dialog))
    shell_web_login_dialog_stop_loading (self->web_login_dialog);
}

/* Sensitivity */

void
shell_auth_prompt_update_sensitivity (ShellAuthPrompt *self,
                                      gboolean         sensitive)
{
  ClutterActor *widget;

  if (sensitive && self->preemptive_answer)
    return;

  if (clutter_actor_is_visible (CLUTTER_ACTOR (self->auth_list)))
    widget = CLUTTER_ACTOR (self->auth_list);
  else if (clutter_actor_is_visible (self->auth_button))
    widget = self->auth_button;
  else if (clutter_actor_is_visible (CLUTTER_ACTOR (self->web_login_dialog)))
    widget = CLUTTER_ACTOR (self->web_login_dialog);
  else
    widget = self->entry;

  if (widget == self->entry)
    clutter_actor_set_reactive (self->next_button, sensitive);

  clutter_actor_set_reactive (widget, sensitive);

  if (sensitive)
    {
      clutter_actor_grab_key_focus (widget);
    }
  else
    {
      clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));
      if (widget == self->password_entry)
        st_password_entry_set_password_visible (ST_PASSWORD_ENTRY (widget), FALSE);
    }
}

/* Entries */

void
shell_auth_prompt_update_entry (ShellAuthPrompt *self,
                                gboolean         secret)
{
  ClutterActor *new_entry = NULL, *inactive = NULL;

  if (secret && self->entry != self->password_entry)
    {
      new_entry = self->password_entry;
      inactive = self->text_entry;
    }
  else if (!secret && self->entry != self->text_entry)
    {
      new_entry = self->text_entry;
      inactive = self->password_entry;
    }

  if (new_entry)
    {
      ClutterText *from = entry_text (inactive);
      ClutterText *to = entry_text (new_entry);
      int cursor = clutter_text_get_cursor_position (from);
      int bound = clutter_text_get_selection_bound (from);

      clutter_actor_replace_child (self->entry_area, self->entry, new_entry);
      self->entry = new_entry;
      self->inactive_entry = inactive;

      clutter_text_set_text (to, clutter_text_get_text (from));
      clutter_text_set_cursor_position (to, cursor);
      clutter_text_set_selection_bound (to, bound);
    }

  shell_actor_set_visible (self->caps_lock_warning, secret);
}

static void close_web_login_dialog (ShellAuthPrompt *self);

void
shell_auth_prompt_set_question (ShellAuthPrompt *self,
                                const char      *question)
{
  st_entry_set_hint_text (ST_ENTRY (self->entry), question);

  clutter_actor_hide (CLUTTER_ACTOR (self->auth_list));
  clutter_actor_hide (self->auth_button);
  close_web_login_dialog (self);

  fade_in_element (self->entry_area);
  shell_auth_prompt_update_sensitivity (self, TRUE);
}

static void
close_web_login_dialog (ShellAuthPrompt *self)
{
  ClutterActor *user = st_bin_get_child (ST_BIN (self->user_well));

  clutter_actor_hide (CLUTTER_ACTOR (self->web_login_dialog));
  if (user)
    shell_user_widget_show_avatar (SHELL_USER_WIDGET (user));
  clutter_actor_show (self->main_box);
}

void
shell_auth_prompt_set_message (ShellAuthPrompt      *self,
                               const char           *message,
                               ShellAuthMessageType  type)
{
  StWidget *label = ST_WIDGET (self->message);

  if (type == SHELL_AUTH_MESSAGE_ERROR)
    st_widget_add_style_class_name (label, "login-dialog-message-warning");
  else
    st_widget_remove_style_class_name (label, "login-dialog-message-warning");

  if (type == SHELL_AUTH_MESSAGE_HINT)
    st_widget_add_style_class_name (label, "login-dialog-message-hint");
  else
    st_widget_remove_style_class_name (label, "login-dialog-message-hint");

  if (message && *message)
    {
      AtkObject *accessible = clutter_actor_get_accessible (CLUTTER_ACTOR (self));

      clutter_actor_remove_all_transitions (self->message);
      st_label_set_text (ST_LABEL (self->message), message);
      clutter_actor_set_opacity (self->message, 255);
      if (accessible)
        g_signal_emit_by_name (accessible, "notification", message, ATK_LIVE_ASSERTIVE);
    }
  else
    {
      clutter_actor_set_opacity (self->message, 0);
    }
}

/* Pending answers */

static void
clear_preemptive_state (ShellAuthPrompt *self)
{
  self->preemptive_input = FALSE;
  g_clear_pointer (&self->preemptive_answer, g_free);
}

static void
set_pending (ShellAuthPrompt *self,
             PendingKind      kind,
             const char      *service)
{
  if (self->pending != PENDING_NONE)
    g_warning ("Auth prompt: a pending authentication request is already active");
  self->pending = kind;
  g_free (self->pending_service);
  self->pending_service = g_strdup (service);
}

typedef struct
{
  ShellAuthPrompt *self;
  PendingKind kind;
  char *service;
  char *arg;
} PendingCall;

static void
on_messages_handled (GObject      *source,
                     GAsyncResult *res,
                     gpointer      data)
{
  PendingCall *call = data;
  g_autoptr (GError) error = NULL;
  ShellUserVerifier *verifier = SHELL_USER_VERIFIER (source);

  if (shell_user_verifier_handle_pending_messages_finish (verifier, res, &error))
    {
      switch (call->kind)
        {
        case PENDING_ANSWER:
          shell_user_verifier_answer (verifier, call->service, call->arg ? call->arg : "");
          break;
        case PENDING_CHOICE:
          shell_user_verifier_select_choice (verifier, call->service, call->arg);
          break;
        case PENDING_BUTTON:
          shell_user_verifier_press_button (verifier, call->service);
          break;
        case PENDING_NONE:
          break;
        }
    }
  else if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_warning ("Auth prompt: handling messages failed: %s", error->message);
    }

  g_object_unref (call->self);
  g_free (call->service);
  g_free (call->arg);
  g_free (call);
}

static void
complete_pending (ShellAuthPrompt *self,
                  const char      *arg)
{
  PendingCall *call;

  if (self->pending == PENDING_NONE)
    {
      g_warning ("Auth prompt: no pending authentication request to complete");
      return;
    }

  call = g_new0 (PendingCall, 1);
  call->self = g_object_ref (self);
  call->kind = self->pending;
  call->service = g_steal_pointer (&self->pending_service);
  call->arg = g_strdup (arg);
  self->pending = PENDING_NONE;

  shell_user_verifier_handle_pending_messages (self->verifier, on_messages_handled, call);
}

/* An answer goes out: verification is in progress only from here */
static void
submit_answer (ShellAuthPrompt *self,
               const char      *answer)
{
  set_verification_status (self, SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS);
  complete_pending (self, answer);
}

static void
activate_next (ShellAuthPrompt *self)
{
  const char *text;

  if (!clutter_actor_get_reactive (self->entry))
    return;

  shell_auth_prompt_update_sensitivity (self, FALSE);

  if (self->entry == self->password_entry)
    start_spinning (self, TRUE);

  text = st_entry_get_text (ST_ENTRY (self->entry));
  /* Typed ahead of the question, the answer waits for it, and the status
   * stays verifying so the first mechanism selection still starts PAM */
  if (self->querying_service)
    {
      submit_answer (self, text);
    }
  else
    {
      g_free (self->preemptive_answer);
      self->preemptive_answer = g_strdup (text);
    }

  self->preemptive_input = FALSE;
  g_signal_emit (self, signals[NEXT], 0);
}

/* What the verifier asks */

static void
begin_query (ShellAuthPrompt *self,
             const char      *service)
{
  if (self->querying_service)
    shell_auth_prompt_clear (self, FALSE);

  g_free (self->querying_service);
  self->querying_service = g_strdup (service);
  set_prompt_step (self, self->prompt_step + 1);
}

static char *
tidy_question (const char *question)
{
  g_autofree char *q = g_strdup (question);
  char *end;

  /* The question comes straight from PAM: "Password:" gets our
   * translation; otherwise drop a trailing colon and the spaces around */
  if (g_str_equal (question, "Password:") || g_str_equal (question, "Password: "))
    return g_strdup (_("Password"));

  end = q + strlen (q);
  while (end > q && end[-1] == ' ')
    end--;
  if (end > q && end[-1] == ':')
    end--;
  else if (end - q >= 3 && g_str_has_prefix (end - 3, "："))
    end -= 3;
  *end = '\0';
  return g_strdup (g_strstrip (q));
}

static void
on_ask_question (ShellUserVerifier *verifier,
                 const char        *service,
                 const char        *question,
                 gboolean           secret,
                 ShellAuthPrompt   *self)
{
  g_autofree char *preemptive = NULL;
  g_autofree char *tidy = NULL;

  begin_query (self, service);
  set_pending (self, PENDING_ANSWER, service);

  preemptive = g_steal_pointer (&self->preemptive_answer);
  clear_preemptive_state (self);
  if (preemptive)
    {
      submit_answer (self, preemptive);
      return;
    }

  shell_auth_prompt_update_entry (self, secret);
  tidy = tidy_question (question);
  shell_auth_prompt_set_question (self, tidy);

  g_signal_emit (self, signals[PROMPTED], 0);
}

static void
on_auth_list_faded (ClutterActor *actor,
                    gboolean      finished,
                    gpointer      data)
{
  g_autoptr (ShellAuthPrompt) self = SHELL_AUTH_PROMPT (data);
  g_autofree char *key = NULL;

  if (!finished)
    return;

  key = g_object_steal_data (G_OBJECT (self), "shell-chosen-key");
  st_label_set_text (ST_LABEL (st_bin_get_child (ST_BIN (self->auth_list_title))), "");
  shell_auth_list_clear (self->auth_list);
  clutter_actor_hide (CLUTTER_ACTOR (self->auth_list));
  if (key)
    complete_pending (self, key);
}

static void
on_auth_list_activate (ShellAuthList   *list,
                       const char      *key,
                       ShellAuthPrompt *self)
{
  if (self->pending != PENDING_CHOICE)
    return;

  clutter_actor_set_reactive (CLUTTER_ACTOR (list), FALSE);
  g_object_set_data_full (G_OBJECT (self), "shell-chosen-key", g_strdup (key), g_free);
  shell_ease_opacity (CLUTTER_ACTOR (list), 0, MESSAGE_FADE_OUT_ANIMATION_TIME / 2,
                      CLUTTER_EASE_OUT_QUAD, on_auth_list_faded, g_object_ref (self));
}

static void
set_choice_list (ShellAuthPrompt *self,
                 const char      *prompt,
                 JsonObject      *choices)
{
  g_autoptr (GList) keys = choices ? json_object_get_members (choices) : NULL;

  shell_auth_list_clear (self->auth_list);
  st_label_set_text (ST_LABEL (st_bin_get_child (ST_BIN (self->auth_list_title))),
                     prompt ? prompt : "");
  for (GList *l = keys; l; l = l->next)
    shell_auth_list_add_item (self->auth_list, l->data,
                              json_object_get_object_member (choices, l->data));

  clutter_actor_hide (self->entry_area);
  fade_in_element (CLUTTER_ACTOR (self->auth_list));
  shell_auth_prompt_update_sensitivity (self, TRUE);
}

static void
on_show_choice_list (ShellUserVerifier *verifier,
                     const char        *service,
                     const char        *prompt,
                     JsonObject        *choices,
                     ShellAuthPrompt   *self)
{
  begin_query (self, service);
  clear_preemptive_state (self);
  set_pending (self, PENDING_CHOICE, service);

  set_choice_list (self, prompt, choices);
  shell_auth_prompt_update_sensitivity (self, TRUE);
  g_signal_emit (self, signals[PROMPTED], 0);
}

typedef struct
{
  ShellUserVerifier *verifier;
  guint serial;
} WiggleAck;

static void
on_message_wiggled (ClutterActor *actor,
                    gboolean      finished,
                    gpointer      data)
{
  WiggleAck *ack = data;

  shell_user_verifier_message_shown (ack->verifier, ack->serial);
  g_object_unref (ack->verifier);
  g_free (ack);
}

static void
on_show_message (ShellUserVerifier    *verifier,
                 const char           *message,
                 ShellAuthMessageType  type,
                 gboolean              wiggle,
                 guint                 serial,
                 ShellAuthPrompt      *self)
{
  shell_auth_prompt_set_message (self, message, type);
  g_signal_emit (self, signals[PROMPTED], 0);

  /* With a message and no way to answer on screen, offer the entry so the
   * answer can be typed ahead */
  if (message && type < SHELL_AUTH_MESSAGE_ERROR &&
      !clutter_actor_is_visible (self->entry_area) &&
      !clutter_actor_is_visible (CLUTTER_ACTOR (self->auth_list)) &&
      !clutter_actor_is_visible (self->auth_button) &&
      !clutter_actor_is_visible (CLUTTER_ACTOR (self->web_login_dialog)))
    {
      fade_in_element (self->entry_area);
      shell_auth_prompt_update_sensitivity (self, TRUE);
    }

  if (wiggle)
    {
      WiggleAck *ack = g_new0 (WiggleAck, 1);

      ack->verifier = g_object_ref (verifier);
      ack->serial = serial;
      shell_ease_wiggle_full (self->message, on_message_wiggled, ack);
    }
  else
    {
      shell_user_verifier_message_shown (verifier, serial);
    }
}

static void
on_show_button (ShellUserVerifier *verifier,
                const char        *service,
                const char        *label,
                ShellAuthPrompt   *self)
{
  begin_query (self, service);
  clear_preemptive_state (self);
  set_pending (self, PENDING_BUTTON, service);

  st_button_set_label (ST_BUTTON (self->auth_button), label);
  fade_in_element (self->auth_button);
  shell_auth_prompt_update_sensitivity (self, TRUE);
  g_signal_emit (self, signals[PROMPTED], 0);
}

static void
on_web_login (ShellUserVerifier *verifier,
              const char        *service,
              const char        *message,
              const char        *url,
              const char        *code,
              ShellAuthPrompt   *self)
{
  ClutterActor *user;

  begin_query (self, service);
  clutter_actor_hide (self->entry_area);
  clear_preemptive_state (self);

  user = st_bin_get_child (ST_BIN (self->user_well));
  if (user)
    shell_user_widget_hide_avatar (SHELL_USER_WIDGET (user));
  clutter_actor_hide (self->main_box);

  shell_web_login_dialog_update (self->web_login_dialog, message, url, code, TRUE);
  fade_in_element (CLUTTER_ACTOR (self->web_login_dialog));
  shell_auth_prompt_update_sensitivity (self, TRUE);

  g_signal_emit (self, signals[PROMPTED], 0);
}

static void
on_verification_failed (ShellUserVerifier *verifier,
                        const char        *service,
                        gboolean           can_retry,
                        ShellAuthPrompt   *self)
{
  gboolean was_querying = g_strcmp0 (self->querying_service, service) == 0;
  JsonObject *selected;

  if (was_querying)
    g_clear_pointer (&self->querying_service, g_free);

  /* Only password authentication retries right away; the others retry
   * through the reset flow */
  selected = shell_user_verifier_get_selected_mechanism (verifier);
  if (can_retry && shell_auth_mechanism_get_boolean (selected, "preemptiveInput"))
    {
      set_verification_status (self, SHELL_AUTH_PROMPT_VERIFYING);
      st_entry_set_text (ST_ENTRY (self->entry), "");
      shell_auth_prompt_start_preemptive_input (self, 0);
    }
  stop_spinning (self, FALSE);

  if (!can_retry)
    set_verification_status (self, SHELL_AUTH_PROMPT_VERIFICATION_FAILED);

  if (was_querying)
    shell_ease_wiggle (self->entry_area);
}

static void
on_verification_complete (ShellUserVerifier *verifier,
                          ShellAuthPrompt   *self)
{
  ClutterActor *widgets[] = { self->main_box, CLUTTER_ACTOR (self->web_login_dialog) };

  stop_spinning (self, TRUE);
  set_verification_status (self, SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED);

  for (guint i = 0; i < G_N_ELEMENTS (widgets); i++)
    {
      clutter_actor_set_reactive (widgets[i], FALSE);
      shell_ease_opacity (widgets[i], 0, MESSAGE_FADE_OUT_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                          NULL, NULL);
    }

  g_signal_emit (self, signals[VERIFICATION_COMPLETE], 0);
}

static void
on_verifier_reset (ShellUserVerifier *verifier,
                   gboolean           soft_reset,
                   gboolean           reuse_entry_text,
                   ShellAuthPrompt   *self)
{
  if (self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED)
    return;
  shell_auth_prompt_reset (self, soft_reset, reuse_entry_text);
}

static void
on_mechanisms_changed (ShellUserVerifier *verifier,
                       JsonArray         *mechanisms,
                       JsonObject        *selected,
                       ShellAuthPrompt   *self)
{
  g_signal_emit (self, signals[MECHANISMS_CHANGED], 0, mechanisms, selected);
}

/* Public API */

typedef struct
{
  ShellAuthPrompt *self;
  ShellHold *hold;
  gint64 start;
  double time;
} TimedLogin;

static gboolean
timed_login_tick (gpointer data)
{
  TimedLogin *t = data;
  double elapsed = (g_get_monotonic_time () - t->start) / (double) G_USEC_PER_SEC;

  clutter_actor_set_scale (t->self->timed_login_indicator, elapsed / t->time, 1.0);
  if (elapsed >= t->time)
    {
      t->self->timed_login_timeout_id = 0;
      shell_hold_release (t->hold);
      return G_SOURCE_REMOVE;
    }
  return G_SOURCE_CONTINUE;
}

static void
timed_login_free (gpointer data)
{
  TimedLogin *t = data;

  g_object_unref (t->hold);
  g_free (t);
}

/**
 * shell_auth_prompt_show_timed_login_indicator:
 * @self: the prompt
 * @time: seconds until the timed login
 *
 * Returns: (transfer full): a hold released when the time is up
 */
ShellHold *
shell_auth_prompt_show_timed_login_indicator (ShellAuthPrompt *self,
                                              double           time)
{
  TimedLogin *t = g_new0 (TimedLogin, 1);

  shell_auth_prompt_hide_timed_login_indicator (self);

  t->self = self;
  t->hold = shell_hold_new ();
  t->start = g_get_monotonic_time ();
  t->time = time;
  self->timed_login_timeout_id = g_timeout_add_full (G_PRIORITY_DEFAULT, 33, timed_login_tick,
                                                     t, timed_login_free);
  g_source_set_name_by_id (self->timed_login_timeout_id, "[nitronic-shell] timed login");
  return g_object_ref (t->hold);
}

void
shell_auth_prompt_hide_timed_login_indicator (ShellAuthPrompt *self)
{
  g_clear_handle_id (&self->timed_login_timeout_id, g_source_remove);
  clutter_actor_set_scale (self->timed_login_indicator, 0, 1.0);
}

void
shell_auth_prompt_clear (ShellAuthPrompt *self,
                         gboolean         reuse_entry_text)
{
  ClutterActor *widgets[] = { self->main_box, CLUTTER_ACTOR (self->web_login_dialog) };

  if (!reuse_entry_text)
    {
      st_entry_set_hint_text (ST_ENTRY (self->entry), "");
      st_entry_set_hint_text (ST_ENTRY (self->inactive_entry), "");
      clutter_actor_hide (self->entry_area);
      st_entry_set_text (ST_ENTRY (self->entry), "");
      st_entry_set_text (ST_ENTRY (self->inactive_entry), "");
      stop_spinning (self, FALSE);
    }

  st_label_set_text (ST_LABEL (st_bin_get_child (ST_BIN (self->auth_list_title))), "");
  shell_auth_list_clear (self->auth_list);
  clutter_actor_hide (CLUTTER_ACTOR (self->auth_list));
  clutter_actor_hide (self->auth_button);
  close_web_login_dialog (self);
  self->pending = PENDING_NONE;
  g_clear_pointer (&self->pending_service, g_free);

  for (guint i = 0; i < G_N_ELEMENTS (widgets); i++)
    {
      clutter_actor_set_opacity (widgets[i], 255);
      clutter_actor_set_reactive (widgets[i], TRUE);
    }
}

/**
 * shell_auth_prompt_get_answer:
 * @self: the prompt
 *
 * Returns: (transfer full): what was typed, ahead of the question or not
 */
char *
shell_auth_prompt_get_answer (ShellAuthPrompt *self)
{
  if (self->preemptive_answer)
    return g_steal_pointer (&self->preemptive_answer);
  return g_strdup (st_entry_get_text (ST_ENTRY (self->entry)));
}

/**
 * shell_auth_prompt_set_user:
 * @self: the prompt
 * @user: (nullable): an #ActUser
 */
void
shell_auth_prompt_set_user (ShellAuthPrompt *self,
                            GObject         *user)
{
  ClutterActor *old = st_bin_get_child (ST_BIN (self->user_well));

  if (old)
    clutter_actor_destroy (old);
  st_bin_set_child (ST_BIN (self->user_well),
                    CLUTTER_ACTOR (shell_user_widget_new (user, CLUTTER_ORIENTATION_VERTICAL)));
}

gboolean
shell_auth_prompt_select_mechanism (ShellAuthPrompt *self,
                                    JsonObject      *mechanism)
{
  guint old_step = self->prompt_step;

  if (self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED ||
      self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS)
    return FALSE;

  set_prompt_step (self, 0);
  if (!shell_user_verifier_select_mechanism (self->verifier, mechanism))
    set_prompt_step (self, old_step);
  /* A mechanism chosen after a failure may start on the open channel with
   * no reset: it is verifying again, so showing the prompt doesn't reset
   * the live conversation */
  else if (self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_FAILED)
    set_verification_status (self, SHELL_AUTH_PROMPT_VERIFYING);
  return TRUE;
}

void
shell_auth_prompt_reset (ShellAuthPrompt *self,
                         gboolean         soft_reset,
                         gboolean         reuse_entry_text)
{
  /* A failed or cancelled handler may destroy the prompt (the unlock
   * dialog going back to its clock with animations off) */
  g_autoptr (ShellAuthPrompt) hold = g_object_ref (self);
  ShellAuthPromptStatus old_status = self->verification_status;
  ShellAuthResetType reset_type;

  set_verification_status (self, SHELL_AUTH_PROMPT_NOT_VERIFYING);
  /* An answer typed ahead survives a reset while verifying */
  if (old_status != SHELL_AUTH_PROMPT_VERIFYING)
    g_clear_pointer (&self->preemptive_answer, g_free);
  set_prompt_step (self, 0);

  if (soft_reset)
    shell_user_verifier_cancel (self->verifier);
  else
    shell_user_verifier_reset (self->verifier);

  reuse_entry_text = reuse_entry_text || self->preemptive_answer || self->preemptive_input;

  g_clear_pointer (&self->querying_service, g_free);
  shell_auth_prompt_clear (self, reuse_entry_text);
  clutter_actor_set_opacity (self->message, 0);
  shell_auth_prompt_update_entry (self, TRUE);

  if (old_status == SHELL_AUTH_PROMPT_VERIFICATION_FAILED)
    g_signal_emit (self, signals[FAILED], 0);
  else if (old_status == SHELL_AUTH_PROMPT_VERIFICATION_CANCELLED)
    g_signal_emit (self, signals[CANCELLED], 0);

  if (!self->verifier)   /* disposed by a handler */
    return;

  if (self->mode == SHELL_AUTH_PROMPT_UNLOCK_ONLY)
    {
      /* The user is fixed on the unlock screen, so the answer is always
       * the user name */
      if (old_status == SHELL_AUTH_PROMPT_VERIFICATION_CANCELLED)
        return;
      reset_type = SHELL_AUTH_RESET_PROVIDE_USERNAME;
    }
  else if (!shell_user_verifier_needs_username (self->verifier))
    {
      /* A smartcard or pre-authenticated credentials came first */
      reset_type = SHELL_AUTH_RESET_DONT_PROVIDE_USERNAME;
    }
  else if (old_status == SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS || soft_reset)
    {
      /* Retrying with the same user */
      reset_type = SHELL_AUTH_RESET_REUSE_USERNAME;
    }
  else
    {
      reset_type = SHELL_AUTH_RESET_PROVIDE_USERNAME;
    }

  g_signal_emit (self, signals[RESET], 0, reset_type);
}

/**
 * shell_auth_prompt_start_preemptive_input:
 * @self: the prompt
 * @unichar: a character typed before the prompt was up, or 0
 */
void
shell_auth_prompt_start_preemptive_input (ShellAuthPrompt *self,
                                          gunichar         unichar)
{
  self->preemptive_input = TRUE;
  shell_auth_prompt_update_sensitivity (self, TRUE);
  if (unichar)
    clutter_text_insert_unichar (entry_text (self->entry), unichar);
}

void
shell_auth_prompt_set_auth_blocked (ShellAuthPrompt *self,
                                    gboolean         blocked)
{
  ClutterActor *content;

  if (!self->parental_shield)
    self->parental_shield = g_object_ref_sink (g_object_new (SHELL_TYPE_PARENTAL_CONTROLS_SHIELD,
                                                             "style-class", "parental-controls-shield",
                                                             "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                                             "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                                             NULL));

  content = blocked ? self->parental_shield : self->input_well;
  if (content != self->main_content)
    {
      clutter_actor_replace_child (CLUTTER_ACTOR (self), self->main_content, content);
      self->main_content = content;
    }

  if (self->main_content == self->input_well)
    clutter_actor_grab_key_focus (self->entry);
}

/**
 * shell_auth_prompt_begin:
 * @self: the prompt
 * @user_name: (nullable): who is authenticating
 * @hold: (nullable): released once the conversation started
 */
void
shell_auth_prompt_begin (ShellAuthPrompt *self,
                         const char      *user_name,
                         ShellHold       *hold)
{
  if (!self->preemptive_input)
    shell_auth_prompt_update_sensitivity (self, FALSE);

  shell_user_verifier_begin (self->verifier, user_name, hold);
  set_verification_status (self, SHELL_AUTH_PROMPT_VERIFYING);
}

typedef struct
{
  ShellAuthPrompt *self;
  ShellAuthPromptDone done;
  gpointer user_data;
  gulong id;
} FinishData;

static gboolean
finish_done (gpointer user_data)
{
  FinishData *data = user_data;

  data->done (data->user_data);
  g_object_unref (data->self);
  g_free (data);
  return G_SOURCE_REMOVE;
}

static void
on_no_more_messages (ShellUserVerifier *verifier,
                     FinishData        *data)
{
  g_signal_handler_disconnect (verifier, data->id);
  shell_user_verifier_clear (verifier);
  /* Not from inside the verifier: done may destroy this prompt and the
   * verifier with it (the unlock dialog finishing with animations off),
   * while the call that ended the queue still uses them. At default
   * priority, ordered with the verifier's GTask completions */
  g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, finish_done, data, NULL),
                           "[nitronic-shell] auth prompt finish");
}

/**
 * shell_auth_prompt_finish:
 * @self: the prompt
 * @done: (scope async): called once the remaining messages were shown
 * @user_data: data for @done
 */
void
shell_auth_prompt_finish (ShellAuthPrompt     *self,
                          ShellAuthPromptDone  done,
                          gpointer             user_data)
{
  FinishData *data;

  if (!shell_user_verifier_has_pending_messages (self->verifier))
    {
      shell_user_verifier_clear (self->verifier);
      done (user_data);
      return;
    }

  data = g_new0 (FinishData, 1);
  data->self = g_object_ref (self);
  data->done = done;
  data->user_data = user_data;
  data->id = g_signal_connect (self->verifier, "no-more-messages",
                               G_CALLBACK (on_no_more_messages), data);
}

void
shell_auth_prompt_cancel (ShellAuthPrompt *self)
{
  if (self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED)
    return;

  /* In a multi-step flow, go back to the first step */
  if (self->prompt_step > 1)
    {
      shell_auth_prompt_reset (self, TRUE, FALSE);
      return;
    }

  if (self->verification_status == SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS)
    {
      self->cancelled_retries++;
      if (self->cancelled_retries > shell_user_verifier_get_allowed_failures (self->verifier))
        set_verification_status (self, SHELL_AUTH_PROMPT_VERIFICATION_FAILED);
    }
  else
    {
      set_verification_status (self, SHELL_AUTH_PROMPT_VERIFICATION_CANCELLED);
    }

  shell_auth_prompt_reset (self, FALSE, FALSE);
}

static void
handle_cancel (ShellAuthPrompt *self)
{
  if (shell_user_verifier_cancel_requested (self->verifier))
    {
      /* Two back: cancelling brings a new prompt, which steps forward again */
      set_prompt_step (self, (int) self->prompt_step - 2);
      return;
    }

  shell_auth_prompt_cancel (self);
}

/* Construction */

static void
on_entry_text_changed (ShellAuthPrompt *self)
{
  if (!shell_user_verifier_has_pending_messages (self->verifier))
    fade_out_message (self);
}

static void
on_cancel_clicked (StButton        *button,
                   int              mouse_button,
                   ShellAuthPrompt *self)
{
  handle_cancel (self);
}

static void
on_next_clicked (StButton        *button,
                 int              mouse_button,
                 ShellAuthPrompt *self)
{
  activate_next (self);
}

static void
on_auth_button_clicked (StButton        *button,
                        int              mouse_button,
                        ShellAuthPrompt *self)
{
  complete_pending (self, NULL);
}

static void
on_web_cancel (ShellWebLoginDialog *dialog,
               ShellAuthPrompt     *self)
{
  handle_cancel (self);
}

static void
on_web_done (ShellWebLoginDialog *dialog,
             ShellAuthPrompt     *self)
{
  shell_user_verifier_web_login_done (self->verifier);
}

static void
on_web_loading (ShellWebLoginDialog *dialog,
                ShellAuthPrompt     *self)
{
  g_signal_emit (self, signals[LOADING], 0, shell_web_login_dialog_get_loading (dialog));
}

static ClutterActor *
new_entry (gboolean password)
{
  ClutterActor *entry = password ? CLUTTER_ACTOR (st_password_entry_new ())
                                 : g_object_new (ST_TYPE_ENTRY, NULL);

  g_object_set (entry, "style-class", "login-dialog-prompt-entry", "can-focus", TRUE,
                "x-expand", TRUE, "y-expand", TRUE, NULL);
  shell_entry_add_context_menu (ST_ENTRY (entry), SHELL_ACTION_MODE_NONE);
  return g_object_ref_sink (entry);
}

static void
init_input_row (ShellAuthPrompt *self)
{
  ClutterActor *spacer;

  self->main_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "login-dialog-button-box",
                                 "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                 "y-expand", FALSE, NULL);
  clutter_actor_add_child (self->input_well, self->main_box);

  self->cancel_button = g_object_new (ST_TYPE_BUTTON, "style-class", "login-dialog-button cancel-button",
                                      "accessible-name", _("Back"),
                                      "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                      "reactive", TRUE, "can-focus", TRUE,
                                      "x-align", CLUTTER_ACTOR_ALIGN_START,
                                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                      "icon-name", "go-previous-symbolic", NULL);
  g_signal_connect (self->cancel_button, "clicked", G_CALLBACK (on_cancel_clicked), self);
  update_cancel_button (self);
  clutter_actor_add_child (self->main_box, self->cancel_button);

  self->auth_list = shell_auth_list_new ();
  clutter_actor_hide (CLUTTER_ACTOR (self->auth_list));
  g_signal_connect (self->auth_list, "activate", G_CALLBACK (on_auth_list_activate), self);
  clutter_actor_add_child (self->input_well, CLUTTER_ACTOR (self->auth_list));

  self->auth_list_title = g_object_new (ST_TYPE_BIN, "style-class", "login-dialog-auth-list-title",
                                        "x-expand", TRUE, "y-expand", TRUE,
                                        "child", g_object_new (ST_TYPE_LABEL,
                                                               "style-class", "login-dialog-auth-list-title-label",
                                                               NULL),
                                        "visible", FALSE, NULL);
  g_object_bind_property (self->auth_list, "visible", self->auth_list_title, "visible", G_BINDING_DEFAULT);
  g_object_bind_property (self->auth_list, "opacity", self->auth_list_title, "opacity", G_BINDING_DEFAULT);
  clutter_actor_add_child (self->main_box, self->auth_list_title);

  clutter_actor_add_constraint (CLUTTER_ACTOR (self->auth_list),
                                clutter_bind_constraint_new (self->auth_list_title, CLUTTER_BIND_WIDTH, 0));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->auth_list),
                                clutter_bind_constraint_new (self->auth_list_title, CLUTTER_BIND_X, 0));

  self->entry_area = g_object_new (ST_TYPE_WIDGET, "style-class", "login-dialog-prompt-entry-area",
                                   "layout-manager", clutter_bin_layout_new (),
                                   "x-expand", TRUE, "y-expand", TRUE, "visible", FALSE, NULL);
  clutter_actor_add_child (self->main_box, self->entry_area);

  self->text_entry = new_entry (FALSE);
  self->password_entry = new_entry (TRUE);
  self->entry = self->password_entry;
  clutter_actor_add_child (self->entry_area, self->entry);
  clutter_actor_grab_key_focus (self->entry);
  self->inactive_entry = self->text_entry;

  self->timed_login_indicator = g_object_new (ST_TYPE_BIN,
                                              "style-class", "login-dialog-timed-login-indicator",
                                              "scale-x", 0.0, NULL);
  clutter_actor_add_child (self->input_well, self->timed_login_indicator);

  for (ClutterActor **e = (ClutterActor *[]) { self->text_entry, self->password_entry, NULL }; *e; e++)
    {
      ClutterText *text = entry_text (*e);

      g_signal_connect_object (text, "text-changed", G_CALLBACK (on_entry_text_changed), self,
                               G_CONNECT_SWAPPED);
      g_signal_connect_object (text, "activate", G_CALLBACK (activate_next), self,
                               G_CONNECT_SWAPPED);
    }

  self->default_button_well = g_object_new (ST_TYPE_WIDGET,
                                            "layout-manager", clutter_bin_layout_new (),
                                            "style-class", "login-dialog-default-button-well",
                                            "x-expand", TRUE,
                                            "x-align", CLUTTER_ACTOR_ALIGN_END,
                                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (self->entry_area, self->default_button_well);

  self->next_button = g_object_new (ST_TYPE_BUTTON, "style-class", "login-dialog-button next-button",
                                    "accessible-name", _("Submit"),
                                    "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                    "reactive", TRUE, "can-focus", FALSE,
                                    "icon-name", "go-next-symbolic", NULL);
  g_signal_connect (self->next_button, "clicked", G_CALLBACK (on_next_clicked), self);
  st_widget_add_style_pseudo_class (ST_WIDGET (self->next_button), "default");
  clutter_actor_add_child (self->default_button_well, self->next_button);

  self->spinner = shell_spinner_new (DEFAULT_BUTTON_WELL_ICON_SIZE, FALSE, FALSE);
  clutter_actor_add_child (self->default_button_well, CLUTTER_ACTOR (self->spinner));

  set_actor_in_default_button_well (self, self->next_button, FALSE);

  self->auth_button = g_object_new (ST_TYPE_BUTTON, "style-class", "login-button",
                                    "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_SECONDARY,
                                    "can-focus", TRUE,
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    "x-expand", TRUE, "y-expand", TRUE, NULL);
  g_signal_connect (self->auth_button, "clicked", G_CALLBACK (on_auth_button_clicked), self);
  clutter_actor_add_child (self->main_box, self->auth_button);

  self->web_login_dialog = shell_web_login_dialog_new ();
  g_signal_connect (self->web_login_dialog, "cancel", G_CALLBACK (on_web_cancel), self);
  g_signal_connect (self->web_login_dialog, "done", G_CALLBACK (on_web_done), self);
  g_signal_connect (self->web_login_dialog, "loading", G_CALLBACK (on_web_loading), self);
  clutter_actor_add_child (self->input_well, CLUTTER_ACTOR (self->web_login_dialog));

  /* Center the rest of the row between the back button and this spacer */
  spacer = clutter_actor_new ();
  clutter_actor_add_constraint (spacer, clutter_bind_constraint_new (self->cancel_button,
                                                                     CLUTTER_BIND_WIDTH, 0));
  clutter_actor_add_child (self->main_box, spacer);
}

static gboolean
shell_auth_prompt_key_press_event (ClutterActor *actor,
                                   ClutterEvent *event)
{
  if (clutter_event_get_key_symbol (event) == CLUTTER_KEY_Escape)
    {
      handle_cancel (SHELL_AUTH_PROMPT (actor));
      return CLUTTER_EVENT_STOP;
    }
  return CLUTTER_EVENT_PROPAGATE;
}

static void
shell_auth_prompt_hide (ClutterActor *actor)
{
  ShellAuthPrompt *self = SHELL_AUTH_PROMPT (actor);

  /* Hidden while being destroyed: the children are gone */
  if (!self->verifier)
    {
      CLUTTER_ACTOR_CLASS (shell_auth_prompt_parent_class)->hide (actor);
      return;
    }

  stop_spinning (self, FALSE);
  CLUTTER_ACTOR_CLASS (shell_auth_prompt_parent_class)->hide (actor);
  clutter_actor_set_opacity (self->message, 0);

  shell_auth_prompt_set_user (self, NULL);

  shell_auth_prompt_update_sensitivity (self, TRUE);
  st_entry_set_text (ST_ENTRY (self->entry), "");
}

static void
shell_auth_prompt_get_property (GObject    *object,
                                guint       prop_id,
                                GValue     *value,
                                GParamSpec *pspec)
{
  ShellAuthPrompt *self = SHELL_AUTH_PROMPT (object);

  switch (prop_id)
    {
    case PROP_VERIFICATION_STATUS:
      g_value_set_uint (value, self->verification_status);
      break;
    case PROP_PROMPT_STEP:
      g_value_set_uint (value, self->prompt_step);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_auth_prompt_set_property (GObject      *object,
                                guint         prop_id,
                                const GValue *value,
                                GParamSpec   *pspec)
{
  ShellAuthPrompt *self = SHELL_AUTH_PROMPT (object);

  switch (prop_id)
    {
    case PROP_VERIFICATION_STATUS:
      set_verification_status (self, g_value_get_uint (value));
      break;
    case PROP_PROMPT_STEP:
      set_prompt_step (self, g_value_get_uint (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_auth_prompt_dispose (GObject *object)
{
  ShellAuthPrompt *self = SHELL_AUTH_PROMPT (object);

  g_clear_handle_id (&self->timed_login_timeout_id, g_source_remove);

  if (self->verifier)
    {
      g_signal_handlers_disconnect_by_data (self->verifier, self);
      shell_user_verifier_destroy (self->verifier);
      g_clear_object (&self->verifier);
    }

  if (self->parental_shield)
    {
      if (self->main_content != self->parental_shield)
        clutter_actor_destroy (self->parental_shield);
      g_clear_object (&self->parental_shield);
    }
  if (self->input_well)
    {
      if (self->main_content != self->input_well)
        clutter_actor_destroy (self->input_well);
      g_clear_object (&self->input_well);
    }

  if (self->text_entry)
    {
      if (self->text_entry != self->entry)
        clutter_actor_destroy (self->text_entry);
      g_clear_object (&self->text_entry);
    }
  if (self->password_entry)
    {
      if (self->password_entry != self->entry)
        clutter_actor_destroy (self->password_entry);
      g_clear_object (&self->password_entry);
    }

  g_clear_object (&self->client);

  G_OBJECT_CLASS (shell_auth_prompt_parent_class)->dispose (object);
}

static void
shell_auth_prompt_finalize (GObject *object)
{
  ShellAuthPrompt *self = SHELL_AUTH_PROMPT (object);

  g_free (self->querying_service);
  g_free (self->pending_service);
  g_free (self->preemptive_answer);
  G_OBJECT_CLASS (shell_auth_prompt_parent_class)->finalize (object);
}

static void
shell_auth_prompt_class_init (ShellAuthPromptClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->get_property = shell_auth_prompt_get_property;
  object_class->set_property = shell_auth_prompt_set_property;
  object_class->dispose = shell_auth_prompt_dispose;
  object_class->finalize = shell_auth_prompt_finalize;
  actor_class->key_press_event = shell_auth_prompt_key_press_event;
  actor_class->hide = shell_auth_prompt_hide;

  props[PROP_VERIFICATION_STATUS] =
    g_param_spec_uint ("verification-status", NULL, NULL,
                       SHELL_AUTH_PROMPT_NOT_VERIFYING, SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS,
                       SHELL_AUTH_PROMPT_NOT_VERIFYING,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_PROMPT_STEP] =
    g_param_spec_uint ("prompt-step", NULL, NULL, 0, G_MAXUINT32, 0,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[CANCELLED] = g_signal_new ("cancelled", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                     G_TYPE_NONE, 0);
  signals[FAILED] = g_signal_new ("failed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                  G_TYPE_NONE, 0);
  signals[NEXT] = g_signal_new ("next", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                G_TYPE_NONE, 0);
  signals[PROMPTED] = g_signal_new ("prompted", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                    G_TYPE_NONE, 0);
  signals[MECHANISMS_CHANGED] =
    g_signal_new ("mechanisms-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, JSON_TYPE_ARRAY, JSON_TYPE_OBJECT);
  signals[RESET] = g_signal_new ("reset", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                 G_TYPE_NONE, 1, G_TYPE_UINT);
  signals[VERIFICATION_COMPLETE] =
    g_signal_new ("verification-complete", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[LOADING] = g_signal_new ("loading", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                   G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_auth_prompt_init (ShellAuthPrompt *self)
{
}

/**
 * shell_auth_prompt_new:
 * @client: the display manager client
 * @mode: whether logging in as someone else is possible
 *
 * Returns: (transfer floating): the prompt
 */
ShellAuthPrompt *
shell_auth_prompt_new (GdmClient           *client,
                       ShellAuthPromptMode  mode)
{
  ShellAuthPrompt *self = g_object_new (SHELL_TYPE_AUTH_PROMPT,
                                        "style-class", "login-dialog-prompt-layout",
                                        "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                        "x-expand", TRUE,
                                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        "reactive", TRUE,
                                        NULL);
  ClutterActor *caps_placeholder;

  self->client = g_object_ref (client);
  self->mode = mode;
  g_signal_connect (self, "notify::prompt-step", G_CALLBACK (update_cancel_button), NULL);

  self->verifier = shell_user_verifier_new (client, mode == SHELL_AUTH_PROMPT_UNLOCK_ONLY);
  g_signal_connect (self->verifier, "ask-question", G_CALLBACK (on_ask_question), self);
  g_signal_connect (self->verifier, "show-message", G_CALLBACK (on_show_message), self);
  g_signal_connect (self->verifier, "show-choice-list", G_CALLBACK (on_show_choice_list), self);
  g_signal_connect (self->verifier, "show-button", G_CALLBACK (on_show_button), self);
  g_signal_connect (self->verifier, "mechanisms-changed", G_CALLBACK (on_mechanisms_changed), self);
  g_signal_connect (self->verifier, "web-login", G_CALLBACK (on_web_login), self);
  g_signal_connect (self->verifier, "verification-failed", G_CALLBACK (on_verification_failed), self);
  g_signal_connect (self->verifier, "verification-complete", G_CALLBACK (on_verification_complete), self);
  g_signal_connect (self->verifier, "reset", G_CALLBACK (on_verifier_reset), self);

  self->user_well = g_object_new (ST_TYPE_BIN, "x-expand", TRUE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->user_well);

  self->input_well = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "login-dialog-input-well",
                                   "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                   "y-align", CLUTTER_ACTOR_ALIGN_START, NULL);
  /* Kept while the parental controls shield takes its place */
  g_object_ref_sink (self->input_well);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->input_well);
  self->main_content = self->input_well;

  init_input_row (self);

  caps_placeholder = g_object_new (ST_TYPE_LABEL, NULL);
  clutter_actor_add_child (self->input_well, caps_placeholder);

  self->caps_lock_warning = CLUTTER_ACTOR (shell_caps_lock_warning_new ());
  g_object_set (self->caps_lock_warning, "x-expand", TRUE,
                "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (self->input_well, self->caps_lock_warning);
  g_object_bind_property (self->caps_lock_warning, "visible", caps_placeholder, "visible",
                          G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);

  self->message = g_object_new (ST_TYPE_LABEL, "opacity", 0,
                                "style-class", "login-dialog-message",
                                "x-expand", TRUE, "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_text_set_line_wrap (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self->message))), TRUE);
  clutter_text_set_ellipsize (CLUTTER_TEXT (st_label_get_clutter_text (ST_LABEL (self->message))), PANGO_ELLIPSIZE_NONE);
  clutter_actor_add_child (self->input_well, self->message);

  return self;
}
