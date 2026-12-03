/*
 * ShellLightbox: a dark translucent shade over the contents of a container,
 * with one child optionally raised above it (highlight). Tracks children added
 * and removed while shown and restores the original stacking when
 * unhighlighted. The radial variant uses a vignette shader (modal dialogs).
 * Replaces js/ui/lightbox.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include "shell-ease.h"
#include "shell-lightbox.h"

#define VIGNETTE_BRIGHTNESS 0.5f
#define VIGNETTE_SHARPNESS 0.7f

/* Radial vignette effect */

#define SHELL_TYPE_RADIAL_EFFECT (shell_radial_effect_get_type ())
G_DECLARE_FINAL_TYPE (ShellRadialEffect, shell_radial_effect, SHELL, RADIAL_EFFECT, ClutterShaderEffect)

struct _ShellRadialEffect
{
  ClutterShaderEffect parent_instance;
  float brightness;
  float sharpness;
};

G_DEFINE_FINAL_TYPE (ShellRadialEffect, shell_radial_effect, CLUTTER_TYPE_SHADER_EFFECT)

enum { RPROP_0, RPROP_BRIGHTNESS, RPROP_SHARPNESS, N_RPROPS };
static GParamSpec *rprops[N_RPROPS];

static const char vignette_declarations[] =
  "uniform float brightness;\n"
  "uniform float vignette_sharpness;\n"
  "float rand(vec2 p) {\n"
  "  return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453123);\n"
  "}\n";

static const char vignette_code[] =
  "cogl_color_out.a = cogl_color_in.a;\n"
  "cogl_color_out.rgb = vec3(0.0, 0.0, 0.0);\n"
  "vec2 position = cogl_tex_coord_in[0].xy - 0.5;\n"
  "float t = clamp(length(1.41421 * position), 0.0, 1.0);\n"
  "float pixel_brightness = mix(1.0, 1.0 - vignette_sharpness, t);\n"
  "cogl_color_out.a *= 1.0 - pixel_brightness * brightness;\n"
  "float noise = 2.0 * rand(position + 0.5) - 1.0;\n"
  "noise = sign(noise) * (1.0 - sqrt(1.0 - abs(noise)));\n"
  "cogl_color_out.a += noise / ((1.0 - cogl_color_out.a) * 255.0);\n";

static CoglSnippet *
shell_radial_effect_get_static_snippet (ClutterShaderEffect *effect)
{
  CoglSnippet *snippet = cogl_snippet_new (COGL_SNIPPET_HOOK_FRAGMENT, vignette_declarations, NULL);
  cogl_snippet_set_replace (snippet, vignette_code);
  return snippet;
}

static void
radial_set (ShellRadialEffect *self, guint prop, float v)
{
  float *field = prop == RPROP_BRIGHTNESS ? &self->brightness : &self->sharpness;

  if (*field == v)
    return;
  *field = v;
  clutter_shader_effect_set_uniform_float (CLUTTER_SHADER_EFFECT (self),
                                           prop == RPROP_BRIGHTNESS ? "brightness" : "vignette_sharpness",
                                           1, 1, field);
  g_object_notify_by_pspec (G_OBJECT (self), rprops[prop]);
}

static void
shell_radial_effect_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  radial_set (SHELL_RADIAL_EFFECT (object), prop_id, g_value_get_float (value));
}

static void
shell_radial_effect_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellRadialEffect *self = SHELL_RADIAL_EFFECT (object);
  g_value_set_float (value, prop_id == RPROP_BRIGHTNESS ? self->brightness : self->sharpness);
}

static void
shell_radial_effect_class_init (ShellRadialEffectClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  CLUTTER_SHADER_EFFECT_CLASS (klass)->get_static_snippet = shell_radial_effect_get_static_snippet;
  object_class->set_property = shell_radial_effect_set_property;
  object_class->get_property = shell_radial_effect_get_property;

  rprops[RPROP_BRIGHTNESS] = g_param_spec_float ("brightness", NULL, NULL, 0, 1, 1,
                                                 G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  rprops[RPROP_SHARPNESS] = g_param_spec_float ("sharpness", NULL, NULL, 0, 1, 0,
                                                G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_RPROPS, rprops);
}

static void
shell_radial_effect_init (ShellRadialEffect *self)
{
  self->brightness = -1;
  self->sharpness = -1;
}

/* Lightbox */

typedef struct
{
  ClutterActor *container;
  GList *children;   /* container's children in stacking order, bottom first */
  ClutterActor *highlighted;
  float fade_factor;
  gboolean radial_effect;
  gboolean active;
  gulong added_id, removed_id;
} ShellLightboxPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellLightbox, shell_lightbox, ST_TYPE_BIN)

enum { PROP_0, PROP_ACTIVE, PROP_CONTAINER, PROP_FADE_FACTOR, PROP_RADIAL_EFFECT, N_PROPS };
static GParamSpec *props[N_PROPS];

static void
on_child_added (ClutterActor *container, ClutterActor *child, ShellLightbox *self)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  ClutterActor *prev = clutter_actor_get_previous_sibling (child);
  gboolean above_me = FALSE;

  for (ClutterActor *a = prev; a; a = clutter_actor_get_previous_sibling (a))
    if (a == CLUTTER_ACTOR (self))
      {
        above_me = TRUE;
        break;
      }

  if (above_me)
    {
      /* Added above the shade (made topmost): move it below the shade */
      clutter_actor_set_child_above_sibling (priv->container, CLUTTER_ACTOR (self), child);
      priv->children = g_list_append (priv->children, child);
    }
  else if (prev == NULL)
    {
      priv->children = g_list_prepend (priv->children, child);
    }
  else
    {
      GList *l = g_list_find (priv->children, prev);
      if (l)
        priv->children = g_list_insert_before (priv->children, l->next, child);
    }
}

static void
on_child_removed (ClutterActor *container, ClutterActor *child, ShellLightbox *self)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);

  priv->children = g_list_remove (priv->children, child);
  if (child == priv->highlighted)
    priv->highlighted = NULL;
}

/**
 * shell_lightbox_highlight:
 * @self: a #ShellLightbox
 * @actor: (nullable): child of the container to raise above the shade
 *
 * Highlights @actor and unhighlights any other; %NULL unhighlights all.
 */
void
shell_lightbox_highlight (ShellLightbox *self, ClutterActor *actor)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  ClutterActor *below = CLUTTER_ACTOR (self);

  if (priv->highlighted == actor)
    return;

  /* Walk top to bottom raising and lowering as needed. If the raised and
   * lowered actors were adjacent, the lowered one needs some other sibling. */
  for (GList *l = g_list_last (priv->children); l; l = l->prev)
    {
      ClutterActor *child = l->data;

      if (child == actor)
        clutter_actor_set_child_above_sibling (priv->container, child, NULL);
      else if (child == priv->highlighted)
        clutter_actor_set_child_below_sibling (priv->container, child, below);
      else
        below = child;
    }

  priv->highlighted = actor;
}

gboolean
shell_lightbox_get_active (ShellLightbox *self)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  return priv->active;
}

static void
set_active (ShellLightbox *self, gboolean active)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  priv->active = active;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ACTIVE]);
}

static void
light_on_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    set_active (SHELL_LIGHTBOX (actor), TRUE);
}

static void
light_off_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    clutter_actor_hide (actor);
}

/**
 * shell_lightbox_light_on:
 * @self: a #ShellLightbox
 * @fade_in_time: milliseconds
 *
 * Shows the shade; #ShellLightbox:active turns on when the fade ends.
 */
void
shell_lightbox_light_on (ShellLightbox *self, guint fade_in_time)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_remove_all_transitions (actor);
  clutter_actor_show (actor);

  if (priv->radial_effect)
    {
      shell_ease_float (actor, "@effects.radial.brightness", VIGNETTE_BRIGHTNESS,
                        fade_in_time, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (actor, "@effects.radial.sharpness", VIGNETTE_SHARPNESS,
                        fade_in_time, CLUTTER_EASE_OUT_QUAD, light_on_done, NULL);
    }
  else
    {
      shell_ease_opacity (actor, (guint8) (255 * priv->fade_factor),
                          fade_in_time, CLUTTER_EASE_OUT_QUAD, light_on_done, NULL);
    }
}

/**
 * shell_lightbox_light_off:
 * @self: a #ShellLightbox
 * @fade_out_time: milliseconds
 *
 * Fades the shade out and hides it.
 */
void
shell_lightbox_light_off (ShellLightbox *self, guint fade_out_time)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_remove_all_transitions (actor);
  set_active (self, FALSE);

  if (priv->radial_effect)
    {
      shell_ease_float (actor, "@effects.radial.brightness", 1.0f,
                        fade_out_time, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (actor, "@effects.radial.sharpness", 0.0f,
                        fade_out_time, CLUTTER_EASE_OUT_QUAD, light_off_done, NULL);
    }
  else
    {
      shell_ease_opacity (actor, 0, fade_out_time, CLUTTER_EASE_OUT_QUAD, light_off_done, NULL);
    }
}

static void
shell_lightbox_constructed (GObject *object)
{
  ShellLightbox *self = SHELL_LIGHTBOX (object);
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  gboolean width_set, height_set;

  G_OBJECT_CLASS (shell_lightbox_parent_class)->constructed (object);

  g_return_if_fail (priv->container != NULL);

  clutter_actor_hide (actor);

  priv->children = clutter_actor_get_children (priv->container);

  if (priv->radial_effect)
    {
      clutter_actor_add_effect_with_name (actor, "radial",
                                          g_object_new (SHELL_TYPE_RADIAL_EFFECT, NULL));
      g_object_set (clutter_actor_get_effect (actor, "radial"),
                    "brightness", 1.0f, "sharpness", 0.0f, NULL);
    }
  else
    {
      clutter_actor_set_opacity (actor, 0);
      st_widget_set_style_class_name (ST_WIDGET (self), "lightbox");
    }

  clutter_actor_add_child (priv->container, actor);
  clutter_actor_set_child_above_sibling (priv->container, actor, NULL);

  g_object_get (self, "natural-width-set", &width_set, "natural-height-set", &height_set, NULL);
  if (!width_set || !height_set)
    clutter_actor_add_constraint (actor, clutter_bind_constraint_new (priv->container,
                                                                      CLUTTER_BIND_ALL, 0));

  priv->added_id = g_signal_connect (priv->container, "child-added",
                                     G_CALLBACK (on_child_added), self);
  priv->removed_id = g_signal_connect (priv->container, "child-removed",
                                       G_CALLBACK (on_child_removed), self);
}

static void
shell_lightbox_destroy (ClutterActor *actor)
{
  ShellLightbox *self = SHELL_LIGHTBOX (actor);
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (self);

  if (priv->container)
    {
      shell_lightbox_highlight (self, NULL);
      g_clear_signal_handler (&priv->added_id, priv->container);
      g_clear_signal_handler (&priv->removed_id, priv->container);
      g_clear_pointer (&priv->children, g_list_free);
      g_clear_weak_pointer (&priv->container);
    }

  CLUTTER_ACTOR_CLASS (shell_lightbox_parent_class)->destroy (actor);
}

static void
shell_lightbox_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (SHELL_LIGHTBOX (object));

  switch (prop_id)
    {
    case PROP_CONTAINER:
      g_set_weak_pointer (&priv->container, g_value_get_object (value));
      break;
    case PROP_FADE_FACTOR:
      priv->fade_factor = g_value_get_float (value);
      break;
    case PROP_RADIAL_EFFECT:
      priv->radial_effect = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_lightbox_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellLightboxPrivate *priv = shell_lightbox_get_instance_private (SHELL_LIGHTBOX (object));

  switch (prop_id)
    {
    case PROP_ACTIVE:
      g_value_set_boolean (value, priv->active);
      break;
    case PROP_CONTAINER:
      g_value_set_object (value, priv->container);
      break;
    case PROP_FADE_FACTOR:
      g_value_set_float (value, priv->fade_factor);
      break;
    case PROP_RADIAL_EFFECT:
      g_value_set_boolean (value, priv->radial_effect);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_lightbox_class_init (ShellLightboxClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->constructed = shell_lightbox_constructed;
  object_class->set_property = shell_lightbox_set_property;
  object_class->get_property = shell_lightbox_get_property;
  actor_class->destroy = shell_lightbox_destroy;

  props[PROP_ACTIVE] = g_param_spec_boolean ("active", NULL, NULL, FALSE,
                                             G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellLightbox:container:
   *
   * The actor whose contents the shade covers; the lightbox adds itself to it.
   */
  props[PROP_CONTAINER] = g_param_spec_object ("container", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                               G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  props[PROP_FADE_FACTOR] = g_param_spec_float ("fade-factor", NULL, NULL, 0, 1,
                                                SHELL_LIGHTBOX_DEFAULT_FADE_FACTOR,
                                                G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_STATIC_STRINGS);
  props[PROP_RADIAL_EFFECT] = g_param_spec_boolean ("radial-effect", NULL, NULL, FALSE,
                                                    G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_lightbox_init (ShellLightbox *self)
{
}

/**
 * shell_lightbox_new:
 * @container: the actor to shade
 * @inhibit_events: whether the shade blocks input to @container
 * @fade_factor: shade opacity when on, 0 to 1
 * @radial_effect: use the vignette shader instead of a flat shade
 *
 * Returns: (transfer none): a new #ShellLightbox, owned by @container
 */
ShellLightbox *
shell_lightbox_new (ClutterActor *container,
                    gboolean      inhibit_events,
                    float         fade_factor,
                    gboolean      radial_effect)
{
  return g_object_new (SHELL_TYPE_LIGHTBOX,
                       "container", container,
                       "reactive", inhibit_events,
                       "fade-factor", fade_factor,
                       "radial-effect", radial_effect,
                       NULL);
}
