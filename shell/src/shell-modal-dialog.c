/*
 * ShellModalDialog: a system-modal dialog over a vignette shade on the
 * current monitor. Takes the modal grab, restores focus on reopen, fades
 * in and out, and can fade the dialog away while keeping the shade (log
 * out in progress). JS dialogs subclass it. Replaces js/ui/modalDialog.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/display.h>

#include "shell-ease.h"
#include "shell-enum-types.h"
#include "shell-global.h"
#include "shell-lightbox.h"
#include "shell-blur-manager.h"
#include "shell-modal-dialog.h"
#include "shell-monitor-constraint.h"

#define OPEN_AND_CLOSE_TIME 100
#define FADE_OUT_DIALOG_TIME 1000

typedef struct
{
  ShellModalDialogState state;
  gboolean has_modal;
  ClutterGrab *grab;

  ShellActionMode action_mode;
  gboolean shell_reactive;
  gboolean should_fade_in;
  gboolean should_fade_out;
  gboolean destroy_on_close;
  char *dialog_style_class;
  gboolean destroyed;

  StWidget *background_stack;
  StBin *background_bin;
  ClutterConstraint *monitor_constraint;
  ShellDialog *dialog_layout;
  ShellLightbox *lightbox;
  ClutterActor *event_blocker;

  ClutterActor *initial_key_focus;   /* weak */
  ClutterActor *saved_key_focus;     /* weak */
} ShellModalDialogPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellModalDialog, shell_modal_dialog, ST_TYPE_WIDGET)

enum
{
  PROP_0,
  PROP_STATE,
  PROP_SHELL_REACTIVE,
  PROP_DIALOG_STYLE_CLASS,
  PROP_ACTION_MODE,
  PROP_SHOULD_FADE_IN,
  PROP_SHOULD_FADE_OUT,
  PROP_DESTROY_ON_CLOSE,
  PROP_DIALOG_LAYOUT,
  PROP_CONTENT_LAYOUT,
  PROP_BUTTON_LAYOUT,
  PROP_BACKGROUND_STACK,
  N_PROPS
};
static GParamSpec *props[N_PROPS];

enum { OPENED, CLOSED, N_SIGNALS };
static guint signals[N_SIGNALS];

static ClutterActor *dialog_group;

/**
 * shell_modal_dialog_set_dialog_group:
 * @group: the layout's modal dialog group
 *
 * Sets the actor new modal dialogs add themselves to.
 */
void
shell_modal_dialog_set_dialog_group (ClutterActor *group)
{
  g_set_weak_pointer (&dialog_group, group);
}

static void
set_state (ShellModalDialog *self, ShellModalDialogState state)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (priv->state == state)
    return;
  priv->state = state;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);
}

ShellModalDialogState
shell_modal_dialog_get_state (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return priv->state;
}

/**
 * shell_modal_dialog_get_dialog_layout:
 * @self: a #ShellModalDialog
 *
 * Returns: (transfer none): the dialog box
 */
ShellDialog *
shell_modal_dialog_get_dialog_layout (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return priv->dialog_layout;
}

/**
 * shell_modal_dialog_get_content_layout:
 * @self: a #ShellModalDialog
 *
 * Returns: (transfer none): the box dialogs put their content in
 */
StBoxLayout *
shell_modal_dialog_get_content_layout (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return priv->dialog_layout ? shell_dialog_get_content_layout (priv->dialog_layout) : NULL;
}

/**
 * shell_modal_dialog_get_button_layout:
 * @self: a #ShellModalDialog
 *
 * Returns: (transfer none): the button row
 */
StWidget *
shell_modal_dialog_get_button_layout (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return priv->dialog_layout ? shell_dialog_get_button_layout (priv->dialog_layout) : NULL;
}

/**
 * shell_modal_dialog_get_background_stack:
 * @self: a #ShellModalDialog
 *
 * Returns: (transfer none): the stack the dialog box sits in, for overlays
 */
StWidget *
shell_modal_dialog_get_background_stack (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return priv->background_stack;
}

/**
 * shell_modal_dialog_add_button:
 * @self: a #ShellModalDialog
 * @label: button label
 * @action: (scope notified) (closure user_data) (destroy destroy) (nullable): run on click or key
 * @user_data: (nullable): data for @action
 * @destroy: (nullable): frees @user_data
 * @key: keysym that activates the button, or 0 (default buttons take Enter)
 * @is_default: whether this is the default button
 *
 * Returns: (transfer none): the new button
 */
StButton *
shell_modal_dialog_add_button (ShellModalDialog  *self,
                               const char        *label,
                               ShellDialogAction  action,
                               gpointer           user_data,
                               GDestroyNotify     destroy,
                               guint              key,
                               gboolean           is_default)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  return shell_dialog_add_button (priv->dialog_layout, label, action, user_data, destroy,
                                  key, is_default);
}

/**
 * shell_modal_dialog_clear_buttons:
 * @self: a #ShellModalDialog
 */
void
shell_modal_dialog_clear_buttons (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  shell_dialog_clear_buttons (priv->dialog_layout);
}

/**
 * shell_modal_dialog_set_initial_key_focus:
 * @self: a #ShellModalDialog
 * @actor: (nullable): actor focused when the dialog takes the grab
 */
void
shell_modal_dialog_set_initial_key_focus (ShellModalDialog *self,
                                          ClutterActor     *actor)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  g_set_weak_pointer (&priv->initial_key_focus, actor);
}

static void
opened_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellModalDialog *self = SHELL_MODAL_DIALOG (actor);
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (priv->destroyed || !finished)
    return;
  set_state (self, SHELL_MODAL_DIALOG_STATE_OPENED);
  g_signal_emit (self, signals[OPENED], 0);
}

static void
fade_open (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ClutterActor *actor = CLUTTER_ACTOR (self);

  g_object_set (priv->monitor_constraint, "index", meta_display_get_current_monitor (display), NULL);

  set_state (self, SHELL_MODAL_DIALOG_STATE_OPENING);

  clutter_actor_set_opacity (CLUTTER_ACTOR (priv->dialog_layout), 255);
  if (priv->lightbox)
    shell_lightbox_light_on (priv->lightbox, 0);
  clutter_actor_set_opacity (actor, 0);
  clutter_actor_show (actor);
  shell_ease_opacity (actor, 255, priv->should_fade_in ? OPEN_AND_CLOSE_TIME : 0,
                      CLUTTER_EASE_OUT_QUAD, opened_done, NULL);
}

/**
 * shell_modal_dialog_push_modal:
 * @self: a #ShellModalDialog
 *
 * Takes the modal grab without changing visibility, focusing what was
 * focused when it was dropped, else the initial key focus.
 *
 * Returns: %TRUE
 */
gboolean
shell_modal_dialog_push_modal (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  ShellGlobal *global = shell_global_get ();

  if (priv->has_modal)
    return TRUE;

  priv->grab = shell_global_push_modal (global, CLUTTER_ACTOR (self), priv->action_mode);
  g_signal_emit_by_name (global, "system-modal-opened");

  priv->has_modal = TRUE;
  if (priv->saved_key_focus)
    {
      clutter_actor_grab_key_focus (priv->saved_key_focus);
      g_clear_weak_pointer (&priv->saved_key_focus);
    }
  else
    {
      ClutterActor *focus = priv->initial_key_focus;
      if (!focus)
        focus = shell_dialog_get_initial_key_focus (priv->dialog_layout);
      clutter_actor_grab_key_focus (focus);
    }

  if (!priv->shell_reactive)
    clutter_actor_set_child_below_sibling (CLUTTER_ACTOR (priv->background_stack),
                                           priv->event_blocker, NULL);
  return TRUE;
}

/**
 * shell_modal_dialog_pop_modal:
 * @self: a #ShellModalDialog
 *
 * Drops the modal grab without closing; the dialog stops taking input, so
 * follow with close() or push_modal() soon.
 */
void
shell_modal_dialog_pop_modal (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  ShellGlobal *global = shell_global_get ();
  ClutterActor *focus;

  if (!priv->has_modal)
    return;

  focus = clutter_stage_get_key_focus (shell_global_get_stage (global));
  if (focus && clutter_actor_contains (CLUTTER_ACTOR (self), focus))
    g_set_weak_pointer (&priv->saved_key_focus, focus);
  else
    g_clear_weak_pointer (&priv->saved_key_focus);

  shell_global_pop_modal (global, priv->grab);
  priv->grab = NULL;
  priv->has_modal = FALSE;

  if (!priv->shell_reactive)
    clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (priv->background_stack),
                                           priv->event_blocker, NULL);
}

/**
 * shell_modal_dialog_open:
 * @self: a #ShellModalDialog
 *
 * Returns: whether the dialog is open or opening
 */
gboolean
shell_modal_dialog_open (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (priv->state == SHELL_MODAL_DIALOG_STATE_OPENED ||
      priv->state == SHELL_MODAL_DIALOG_STATE_OPENING)
    return TRUE;

  if (!shell_modal_dialog_push_modal (self))
    return FALSE;

  fade_open (self);
  return TRUE;
}

static void
close_complete (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  set_state (self, SHELL_MODAL_DIALOG_STATE_CLOSED);
  clutter_actor_hide (CLUTTER_ACTOR (self));
  g_signal_emit (self, signals[CLOSED], 0);

  if (priv->destroy_on_close && !priv->destroyed)
    clutter_actor_destroy (CLUTTER_ACTOR (self));
}

static void
closed_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (SHELL_MODAL_DIALOG (actor));

  /* open() during the fade cuts it short and owns the dialog again */
  if (finished && !priv->destroyed)
    close_complete (SHELL_MODAL_DIALOG (actor));
}

/**
 * shell_modal_dialog_close:
 * @self: a #ShellModalDialog
 *
 * Drops the grab and fades out; destroys the dialog afterwards if
 * #ShellModalDialog:destroy-on-close is set.
 */
void
shell_modal_dialog_close (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (priv->state == SHELL_MODAL_DIALOG_STATE_CLOSED ||
      priv->state == SHELL_MODAL_DIALOG_STATE_CLOSING)
    return;

  set_state (self, SHELL_MODAL_DIALOG_STATE_CLOSING);
  shell_modal_dialog_pop_modal (self);
  g_clear_weak_pointer (&priv->saved_key_focus);

  if (priv->should_fade_out)
    shell_ease_opacity (CLUTTER_ACTOR (self), 0, OPEN_AND_CLOSE_TIME,
                        CLUTTER_EASE_OUT_QUAD, closed_done, NULL);
  else
    close_complete (self);
}

static void
faded_out_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellModalDialog *self = data;
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (finished && !priv->destroyed)
    set_state (self, SHELL_MODAL_DIALOG_STATE_FADED_OUT);
}

/**
 * shell_modal_dialog_fade_out_dialog:
 * @self: a #ShellModalDialog
 *
 * Like close(), but fades only the dialog, slowly, and keeps the shade:
 * shows a response was taken while it is processed (e.g. logging out).
 * open() brings the dialog back; close() removes the shade.
 */
void
shell_modal_dialog_fade_out_dialog (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  if (priv->state == SHELL_MODAL_DIALOG_STATE_CLOSED ||
      priv->state == SHELL_MODAL_DIALOG_STATE_CLOSING ||
      priv->state == SHELL_MODAL_DIALOG_STATE_FADED_OUT)
    return;

  shell_modal_dialog_pop_modal (self);
  shell_ease_opacity (CLUTTER_ACTOR (priv->dialog_layout), 0, FADE_OUT_DIALOG_TIME,
                      CLUTTER_EASE_OUT_QUAD, faded_out_done, self);
}

static void
shell_modal_dialog_constructed (GObject *object)
{
  ShellModalDialog *self = SHELL_MODAL_DIALOG (object);
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  ShellGlobal *global = shell_global_get ();
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (global));

  G_OBJECT_CLASS (shell_modal_dialog_parent_class)->constructed (object);

  if (dialog_group)
    clutter_actor_add_child (dialog_group, actor);
  else
    g_warning ("ShellModalDialog: no dialog group set");

  clutter_actor_add_constraint (actor, clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));

  priv->background_stack = g_object_new (ST_TYPE_WIDGET,
                                         "layout-manager", clutter_bin_layout_new (),
                                         "x-expand", TRUE,
                                         "y-expand", TRUE,
                                         NULL);
  priv->background_bin = g_object_new (ST_TYPE_BIN, "child", priv->background_stack, NULL);
  priv->monitor_constraint = shell_monitor_constraint_new ();
  clutter_actor_add_constraint (CLUTTER_ACTOR (priv->background_bin), priv->monitor_constraint);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->background_bin));

  priv->dialog_layout = shell_dialog_new (CLUTTER_ACTOR (priv->background_stack),
                                          priv->dialog_style_class);

  if (!priv->shell_reactive)
    {
      priv->lightbox = shell_lightbox_new (actor, TRUE, SHELL_LIGHTBOX_DEFAULT_FADE_FACTOR, TRUE);
      shell_lightbox_highlight (priv->lightbox, CLUTTER_ACTOR (priv->background_bin));

      priv->event_blocker = clutter_actor_new ();
      clutter_actor_set_reactive (priv->event_blocker, TRUE);
      clutter_actor_add_child (CLUTTER_ACTOR (priv->background_stack), priv->event_blocker);
    }

  st_focus_manager_add_group (st_focus_manager_get_for_stage (CLUTTER_STAGE (stage)),
                              ST_WIDGET (priv->dialog_layout));

  if (!priv->shell_reactive)
    shell_blur_manager_add (shell_blur_manager_get_default (), actor, SHELL_BLUR_TARGET_DIALOG);
}

static void
shell_modal_dialog_destroy (ClutterActor *actor)
{
  ShellModalDialog *self = SHELL_MODAL_DIALOG (actor);
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  priv->destroyed = TRUE;
  /* The global modal stack pops a destroyed actor's grab itself */
  priv->has_modal = FALSE;
  priv->grab = NULL;
  g_clear_weak_pointer (&priv->initial_key_focus);
  g_clear_weak_pointer (&priv->saved_key_focus);

  CLUTTER_ACTOR_CLASS (shell_modal_dialog_parent_class)->destroy (actor);

  priv->dialog_layout = NULL;
  priv->background_stack = NULL;
  priv->lightbox = NULL;
  priv->event_blocker = NULL;
}

static void
shell_modal_dialog_finalize (GObject *object)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (SHELL_MODAL_DIALOG (object));

  g_free (priv->dialog_style_class);
  G_OBJECT_CLASS (shell_modal_dialog_parent_class)->finalize (object);
}

static void
shell_modal_dialog_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (SHELL_MODAL_DIALOG (object));

  switch (prop_id)
    {
    case PROP_SHELL_REACTIVE:
      priv->shell_reactive = g_value_get_boolean (value);
      break;
    case PROP_DIALOG_STYLE_CLASS:
      priv->dialog_style_class = g_value_dup_string (value);
      break;
    case PROP_ACTION_MODE:
      priv->action_mode = g_value_get_uint (value);
      break;
    case PROP_SHOULD_FADE_IN:
      priv->should_fade_in = g_value_get_boolean (value);
      break;
    case PROP_SHOULD_FADE_OUT:
      priv->should_fade_out = g_value_get_boolean (value);
      break;
    case PROP_DESTROY_ON_CLOSE:
      priv->destroy_on_close = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_modal_dialog_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellModalDialog *self = SHELL_MODAL_DIALOG (object);
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);

  switch (prop_id)
    {
    case PROP_STATE:
      g_value_set_enum (value, priv->state);
      break;
    case PROP_SHELL_REACTIVE:
      g_value_set_boolean (value, priv->shell_reactive);
      break;
    case PROP_DIALOG_STYLE_CLASS:
      g_value_set_string (value, priv->dialog_style_class);
      break;
    case PROP_ACTION_MODE:
      g_value_set_uint (value, priv->action_mode);
      break;
    case PROP_SHOULD_FADE_IN:
      g_value_set_boolean (value, priv->should_fade_in);
      break;
    case PROP_SHOULD_FADE_OUT:
      g_value_set_boolean (value, priv->should_fade_out);
      break;
    case PROP_DESTROY_ON_CLOSE:
      g_value_set_boolean (value, priv->destroy_on_close);
      break;
    case PROP_DIALOG_LAYOUT:
      g_value_set_object (value, priv->dialog_layout);
      break;
    case PROP_CONTENT_LAYOUT:
      g_value_set_object (value, shell_modal_dialog_get_content_layout (self));
      break;
    case PROP_BUTTON_LAYOUT:
      g_value_set_object (value, shell_modal_dialog_get_button_layout (self));
      break;
    case PROP_BACKGROUND_STACK:
      g_value_set_object (value, priv->background_stack);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_modal_dialog_class_init (ShellModalDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  const GParamFlags ctor = G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS;
  const GParamFlags ro = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;

  object_class->constructed = shell_modal_dialog_constructed;
  object_class->finalize = shell_modal_dialog_finalize;
  object_class->set_property = shell_modal_dialog_set_property;
  object_class->get_property = shell_modal_dialog_get_property;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_modal_dialog_destroy;

  props[PROP_STATE] = g_param_spec_enum ("state", NULL, NULL, SHELL_TYPE_MODAL_DIALOG_STATE,
                                         SHELL_MODAL_DIALOG_STATE_CLOSED,
                                         ro | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellModalDialog:shell-reactive:
   *
   * Leaves the rest of the shell usable: no shade, no event blocker.
   */
  props[PROP_SHELL_REACTIVE] = g_param_spec_boolean ("shell-reactive", NULL, NULL, FALSE, ctor);
  props[PROP_DIALOG_STYLE_CLASS] = g_param_spec_string ("dialog-style-class", NULL, NULL, NULL, ctor);
  /**
   * ShellModalDialog:action-mode:
   *
   * The #ShellActionMode while the dialog holds the grab.
   */
  props[PROP_ACTION_MODE] = g_param_spec_uint ("action-mode", NULL, NULL, 0, G_MAXUINT,
                                               SHELL_ACTION_MODE_SYSTEM_MODAL, ctor);
  props[PROP_SHOULD_FADE_IN] = g_param_spec_boolean ("should-fade-in", NULL, NULL, TRUE, ctor);
  props[PROP_SHOULD_FADE_OUT] = g_param_spec_boolean ("should-fade-out", NULL, NULL, TRUE, ctor);
  props[PROP_DESTROY_ON_CLOSE] = g_param_spec_boolean ("destroy-on-close", NULL, NULL, TRUE, ctor);
  props[PROP_DIALOG_LAYOUT] = g_param_spec_object ("dialog-layout", NULL, NULL, SHELL_TYPE_DIALOG, ro);
  props[PROP_CONTENT_LAYOUT] = g_param_spec_object ("content-layout", NULL, NULL, ST_TYPE_BOX_LAYOUT, ro);
  props[PROP_BUTTON_LAYOUT] = g_param_spec_object ("button-layout", NULL, NULL, ST_TYPE_WIDGET, ro);
  props[PROP_BACKGROUND_STACK] = g_param_spec_object ("background-stack", NULL, NULL, ST_TYPE_WIDGET, ro);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[OPENED] = g_signal_new ("opened", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[CLOSED] = g_signal_new ("closed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_modal_dialog_init (ShellModalDialog *self)
{
  ShellModalDialogPrivate *priv = shell_modal_dialog_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  priv->state = SHELL_MODAL_DIALOG_STATE_CLOSED;
  priv->should_fade_in = TRUE;
  priv->should_fade_out = TRUE;
  priv->destroy_on_close = TRUE;
  priv->action_mode = SHELL_ACTION_MODE_SYSTEM_MODAL;

  clutter_actor_hide (actor);
  clutter_actor_set_reactive (actor, TRUE);
  clutter_actor_set_position (actor, 0, 0);
  clutter_actor_set_accessible_role (actor, ATK_ROLE_DIALOG);
}
