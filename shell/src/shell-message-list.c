/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The notification list of the calendar menu: media players first, then one
 * group per notification source, stacked when collapsed and expanded in place.
 */
#include "config.h"

#include <glib/gi18n-lib.h>
#include <graphene.h>

#include "shell-message-list.h"

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-message.h"
#include "shell-mpris.h"
#include "shell-notification.h"

#define MESSAGE_ANIMATION_TIME 100
#define EXPANDED_GROUP_OVERSHOT_HEIGHT 50
#define GROUP_EXPANSION_TIME 200
#define MAX_VISIBLE_STACKED_MESSAGES 3
#define ADDITIONAL_BOTTOM_MARGIN_EXPANDED_GROUP 15
#define WIDTH_OFFSET_STACKED 6
#define HEIGHT_OFFSET_STACKED 10
#define HEIGHT_OFFSET_REDUCTION_STACKED 1.4

/* Wraps a message for the list; scales from the middle when added/removed. */
static ClutterActor *
make_item (ClutterActor *message)
{
  ClutterActor *item = g_object_new (ST_TYPE_BIN,
                                     "child", message,
                                     "can-focus", FALSE,
                                     "layout-manager", shell_scale_layout_new (),
                                     "pivot-point", &GRAPHENE_POINT_INIT (0.5, 0.5),
                                     "scale-x", 0.0,
                                     "scale-y", 0.0,
                                     NULL);
  return item;
}

static void
ease_scale (ClutterActor  *actor,
            double         to,
            ShellEaseDone  done,
            gpointer       data)
{
  shell_ease_float (actor, "scale-x", to, MESSAGE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "scale-y", to, MESSAGE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, done, data);
}

static gboolean
is_critical (ShellNotification *notification)
{
  return shell_notification_get_urgency (notification) == SHELL_NOTIFICATION_URGENCY_CRITICAL;
}

/* MessageGroupExpanderLayout: stacks a group's messages when collapsed */

#define MESSAGE_TYPE_GROUP_EXPANDER_LAYOUT (message_group_expander_layout_get_type ())
G_DECLARE_FINAL_TYPE (MessageGroupExpanderLayout, message_group_expander_layout,
                      MESSAGE, GROUP_EXPANDER_LAYOUT, ClutterLayoutManager)

struct _MessageGroupExpanderLayout
{
  ClutterLayoutManager parent_instance;

  ClutterActor *cover;  /* weak */
  ClutterActor *header; /* weak */
  double expansion;
};

G_DEFINE_FINAL_TYPE (MessageGroupExpanderLayout, message_group_expander_layout,
                     CLUTTER_TYPE_LAYOUT_MANAGER)

enum
{
  LAYOUT_PROP_0,
  LAYOUT_PROP_EXPANSION,
};

static void
expander_layout_get_expanded_height (MessageGroupExpanderLayout *self,
                                     ClutterActor               *container,
                                     float                       for_width,
                                     float                      *min_p,
                                     float                      *nat_p)
{
  float min = 0, nat = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      if (child == self->cover)
        continue;

      clutter_actor_get_preferred_height (child, for_width, &child_min, &child_nat);
      min += child_min;
      nat += child_nat;
    }

  /* Extra room after an expanded group */
  if (min_p)
    *min_p = min + ADDITIONAL_BOTTOM_MARGIN_EXPANDED_GROUP;
  if (nat_p)
    *nat_p = nat + ADDITIONAL_BOTTOM_MARGIN_EXPANDED_GROUP;
}

static void
expander_layout_get_preferred_width (ClutterLayoutManager *manager,
                                     ClutterActor         *container,
                                     float                 for_height,
                                     float                *min_p,
                                     float                *nat_p)
{
  MessageGroupExpanderLayout *self = MESSAGE_GROUP_EXPANDER_LAYOUT (manager);
  float min = 0, nat = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      /* The cover takes no room; measuring starts over after it */
      if (child == self->cover)
        {
          min = nat = 0;
          continue;
        }
      if (!clutter_actor_is_visible (child))
        continue;

      clutter_actor_get_preferred_width (child, for_height, &child_min, &child_nat);
      min = MAX (min, child_min);
      nat = MAX (nat, child_nat);
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static void
expander_layout_get_preferred_height (ClutterLayoutManager *manager,
                                      ClutterActor         *container,
                                      float                 for_width,
                                      float                *min_p,
                                      float                *nat_p)
{
  MessageGroupExpanderLayout *self = MESSAGE_GROUP_EXPANDER_LAYOUT (manager);
  float offset = HEIGHT_OFFSET_STACKED;
  float min = 0, nat = 0, min_expanded, nat_expanded;
  int visible_count = MAX_VISIBLE_STACKED_MESSAGES;

  for (ClutterActor *child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      /* The header sits behind the stacked messages */
      if (child == self->cover || child == self->header)
        continue;
      if (!clutter_actor_is_visible (child))
        continue;

      /* The first message is always fully shown */
      if (min == 0 || nat == 0)
        {
          clutter_actor_get_preferred_height (child, for_width, &min, &nat);
        }
      else
        {
          min += offset;
          nat += offset;
          offset /= HEIGHT_OFFSET_REDUCTION_STACKED;
        }

      if (--visible_count == 0)
        break;
    }

  expander_layout_get_expanded_height (self, container, for_width, &min_expanded, &nat_expanded);

  if (min_p)
    *min_p = min + self->expansion * (min_expanded - min);
  if (nat_p)
    *nat_p = nat + self->expansion * (nat_expanded - nat);
}

static void
expander_layout_allocate (ClutterLayoutManager  *manager,
                          ClutterActor          *container,
                          const ClutterActorBox *allocation)
{
  MessageGroupExpanderLayout *self = MESSAGE_GROUP_EXPANDER_LAYOUT (manager);
  ClutterActorBox box = *allocation;
  float child_width = box.x2 - box.x1;
  float full_y2 = box.y2;
  float height_offset = HEIGHT_OFFSET_STACKED;
  ClutterActor *top, *child;

  if (clutter_actor_is_visible (self->cover))
    clutter_actor_allocate (self->cover, &box);

  if (clutter_actor_is_visible (self->header))
    {
      float min;

      clutter_actor_get_preferred_height (self->header, child_width, &min, NULL);
      box.y2 = box.y1 + min;
      clutter_actor_allocate (self->header, &box);
      box.y1 += self->expansion * (box.y2 - box.y1);
    }

  /* No messages: only the cover and the header */
  if (clutter_actor_get_n_children (container) < 3)
    return;

  /* Children: the top message, the cover, the stacked messages, the header */
  top = clutter_actor_get_first_child (container);
  {
    float min;

    clutter_actor_get_preferred_height (top, child_width, &min, NULL);
    box.y2 = box.y1 + min;
    clutter_actor_allocate (top, &box);
  }

  for (child = clutter_actor_get_next_sibling (self->cover);
       child && child != self->header;
       child = clutter_actor_get_next_sibling (child))
    {
      float min, width_offset;

      clutter_actor_get_preferred_height (child, child_width, &min, NULL);

      /* Narrower when collapsed */
      width_offset = (1.0 - self->expansion) * WIDTH_OFFSET_STACKED;
      box.x1 += width_offset;
      box.x2 -= width_offset;

      /* Stacked with a small reveal when collapsed */
      box.y2 += height_offset + self->expansion * (min - height_offset);
      if (box.y2 > full_y2)
        box.y2 = full_y2;
      else
        height_offset /= HEIGHT_OFFSET_REDUCTION_STACKED;
      box.y1 = box.y2 - min;

      clutter_actor_allocate (child, &box);
    }
}

static void
expander_layout_set_property (GObject      *object,
                              guint         prop_id,
                              const GValue *value,
                              GParamSpec   *pspec)
{
  MessageGroupExpanderLayout *self = MESSAGE_GROUP_EXPANDER_LAYOUT (object);
  double v;

  switch (prop_id)
    {
    case LAYOUT_PROP_EXPANSION:
      v = CLAMP (g_value_get_double (value), 0, 1);
      if (v == self->expansion)
        return;
      self->expansion = v;
      g_object_notify_by_pspec (object, pspec);
      clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
expander_layout_get_property (GObject    *object,
                              guint       prop_id,
                              GValue     *value,
                              GParamSpec *pspec)
{
  MessageGroupExpanderLayout *self = MESSAGE_GROUP_EXPANDER_LAYOUT (object);

  switch (prop_id)
    {
    case LAYOUT_PROP_EXPANSION:
      g_value_set_double (value, self->expansion);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
message_group_expander_layout_class_init (MessageGroupExpanderLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->set_property = expander_layout_set_property;
  object_class->get_property = expander_layout_get_property;
  layout_class->get_preferred_width = expander_layout_get_preferred_width;
  layout_class->get_preferred_height = expander_layout_get_preferred_height;
  layout_class->allocate = expander_layout_allocate;

  g_object_class_install_property (object_class, LAYOUT_PROP_EXPANSION,
    g_param_spec_double ("expansion", NULL, NULL, 0, 1, 0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY));
}

static void
message_group_expander_layout_init (MessageGroupExpanderLayout *self)
{
}

/* NotificationMessageGroup: the messages of one source */

#define MESSAGE_TYPE_GROUP (message_group_get_type ())
G_DECLARE_FINAL_TYPE (MessageGroup, message_group, MESSAGE, GROUP, StWidget)

struct _MessageGroup
{
  StWidget parent_instance;

  ShellNotificationSource *source;
  MessageGroupExpanderLayout *layout;
  ClutterActor *cover;
  ClutterActor *header;
  gboolean expanded;
  GHashTable *messages; /* ShellNotification → ShellNotificationMessage */
  int n_urgent;
  ClutterActor *focus_child;
};

G_DEFINE_FINAL_TYPE (MessageGroup, message_group, ST_TYPE_WIDGET)

enum
{
  GROUP_PROP_0,
  GROUP_PROP_EXPANDED,
  GROUP_PROP_HAS_URGENT,
  GROUP_PROP_FOCUS_CHILD,
  GROUP_N_PROPS
};

static GParamSpec *group_props[GROUP_N_PROPS];

enum
{
  GROUP_NOTIFICATION_ADDED,
  GROUP_EXPAND_TOGGLE_REQUESTED,
  GROUP_N_SIGNALS
};

static guint group_signals[GROUP_N_SIGNALS];

static gboolean
message_group_get_expanded (MessageGroup *self)
{
  /* A group with one message counts as expanded */
  return self->expanded || g_hash_table_size (self->messages) == 1;
}

static gboolean
message_group_get_has_urgent (MessageGroup *self)
{
  return self->n_urgent > 0;
}

static void
request_expand_toggle (MessageGroup *self)
{
  g_signal_emit (self, group_signals[GROUP_EXPAND_TOGGLE_REQUESTED], 0);
}

/* Keeps the cover right below the top message */
static void
ensure_cover_position (MessageGroup *self)
{
  if (clutter_actor_get_n_children (CLUTTER_ACTOR (self)) > 2)
    clutter_actor_set_child_at_index (CLUTTER_ACTOR (self), self->cover, 1);
}

static void
update_stacked_messages_fade (MessageGroup *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *top, *child;
  gboolean expanded = message_group_get_expanded (self);
  int position = 0;

  if (clutter_actor_get_n_children (actor) < 3)
    return;

  /* A message may have moved, so update all of them */
  top = clutter_actor_get_first_child (actor);
  st_widget_remove_style_pseudo_class (ST_WIDGET (st_bin_get_child (ST_BIN (top))), "second-in-stack");
  st_widget_remove_style_pseudo_class (ST_WIDGET (st_bin_get_child (ST_BIN (top))), "lower-in-stack");

  for (child = clutter_actor_get_next_sibling (self->cover);
       child && child != self->header;
       child = clutter_actor_get_next_sibling (child), position++)
    {
      StWidget *message = ST_WIDGET (st_bin_get_child (ST_BIN (child)));

      st_widget_remove_style_pseudo_class (message, "second-in-stack");
      st_widget_remove_style_pseudo_class (message, "lower-in-stack");
      if (expanded)
        continue;

      /* The third message and lower share a class; they aren't visible */
      st_widget_add_style_pseudo_class (message, position == 0 ? "second-in-stack" : "lower-in-stack");
    }
}

static void
on_expand_done (ClutterActor *actor, gboolean finished, gpointer data)
{
}

static void
message_group_expand (MessageGroup *self)
{
  g_auto (GValue) v = G_VALUE_INIT;

  if (self->expanded)
    return;

  clutter_actor_show (self->header);
  self->expanded = TRUE;
  update_stacked_messages_fade (self);
  g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_EXPANDED]);
  clutter_actor_hide (self->cover);

  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, 1);
  shell_ease_property (CLUTTER_ACTOR (self), "@layout.expansion", &v, GROUP_EXPANSION_TIME,
                       CLUTTER_EASE_OUT_QUAD, on_expand_done, NULL);
}

typedef struct
{
  ShellEaseDone done;
  gpointer data;
} CollapseData;

static void
on_collapse_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  CollapseData *cd = data;
  MessageGroup *self = MESSAGE_GROUP (actor);

  if (!self->expanded)
    clutter_actor_hide (self->header);

  if (cd->done)
    cd->done (actor, finished, cd->data);
  g_free (cd);
}

static void
message_group_collapse (MessageGroup  *self,
                        ShellEaseDone  done,
                        gpointer       data)
{
  g_auto (GValue) v = G_VALUE_INIT;
  GHashTableIter iter;
  gpointer message;
  CollapseData *cd;

  if (!self->expanded)
    {
      if (done)
        done (CLUTTER_ACTOR (self), TRUE, data);
      return;
    }

  g_hash_table_iter_init (&iter, self->messages);
  while (g_hash_table_iter_next (&iter, NULL, &message))
    shell_message_unexpand (message, TRUE);

  /* Focus moves to the fully visible message */
  if (self->focus_child && clutter_actor_has_key_focus (self->focus_child))
    {
      ClutterActor *top = clutter_actor_get_first_child (CLUTTER_ACTOR (self));
      ClutterActor *top_message = ST_IS_BIN (top) ? st_bin_get_child (ST_BIN (top)) : NULL;

      if (top_message)
        clutter_actor_grab_key_focus (top_message);
    }

  self->expanded = FALSE;
  g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_EXPANDED]);
  clutter_actor_show (self->cover);
  update_stacked_messages_fade (self);

  cd = g_new0 (CollapseData, 1);
  cd->done = done;
  cd->data = data;
  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, 0);
  shell_ease_property (CLUTTER_ACTOR (self), "@layout.expansion", &v, GROUP_EXPANSION_TIME,
                       CLUTTER_EASE_OUT_QUAD, on_collapse_done, cd);
}

static float
message_group_get_expanded_height (MessageGroup *self)
{
  float min;

  expander_layout_get_expanded_height (self->layout, CLUTTER_ACTOR (self), -1, &min, NULL);
  return min;
}

static void
message_group_close (MessageGroup *self)
{
  GList *messages = g_hash_table_get_values (self->messages);

  /* Closing the group closes all of its messages */
  for (GList *l = messages; l; l = l->next)
    {
      g_signal_handlers_disconnect_by_data (l->data, self);
      shell_message_close (l->data);
    }
  g_list_free (messages);
}

typedef struct
{
  MessageGroup *group;
  int index;
} MoveData;

static void
on_group_move_shrunk (ClutterActor *item, gboolean finished, gpointer data)
{
  MoveData *md = data;
  MessageGroup *self = md->group;
  int index = md->index;

  g_free (md);
  if (!finished || clutter_actor_get_parent (item) != CLUTTER_ACTOR (self))
    return;

  /* Below the top message, skip the cover */
  if (index > 0)
    index += 1;

  clutter_actor_set_child_at_index (CLUTTER_ACTOR (self), item, index);
  ensure_cover_position (self);
  update_stacked_messages_fade (self);
  ease_scale (item, 1, NULL, NULL);
}

static void
group_move_message (MessageGroup *self, ClutterActor *message, int index)
{
  ClutterActor *item = clutter_actor_get_parent (message);
  MoveData *md;

  if (clutter_actor_get_child_at_index (CLUTTER_ACTOR (self), index) == item)
    return;

  md = g_new0 (MoveData, 1);
  md->group = self;
  md->index = index;
  ease_scale (item, 0, on_group_move_shrunk, md);
}

static void
on_urgency_changed (ShellNotification *notification,
                    GParamSpec        *pspec,
                    ClutterActor      *message)
{
  ClutterActor *item = clutter_actor_get_parent (message);
  MessageGroup *self = item ? MESSAGE_GROUP (clutter_actor_get_parent (item)) : NULL;
  gboolean urgent = is_critical (notification);
  gboolean had_urgent;

  if (!self || g_hash_table_lookup (self->messages, notification) != message)
    return;

  had_urgent = message_group_get_has_urgent (self);
  if (urgent)
    self->n_urgent++;
  else
    self->n_urgent--;

  group_move_message (self, message, urgent ? 0 : self->n_urgent);
  if (had_urgent != message_group_get_has_urgent (self))
    g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_HAS_URGENT]);
}

static void
on_message_key_focus_in (ClutterActor *message, MessageGroup *self)
{
  if (self->focus_child == message)
    return;

  self->focus_child = message;
  g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_FOCUS_CHILD]);
}

static void
on_message_expanded (ClutterActor *message, MessageGroup *self)
{
  if (!message_group_get_expanded (self))
    request_expand_toggle (self);
}

static void
on_message_close (ClutterActor *message, MessageGroup *self)
{
  /* Closing a message of a collapsed group closes the whole group */
  if (!message_group_get_expanded (self))
    {
      g_signal_stop_emission_by_name (message, "close");
      message_group_close (self);
    }
}

static void
on_message_clicked (ClutterActor *message, int button, MessageGroup *self)
{
  if (!message_group_get_expanded (self))
    {
      g_signal_stop_emission_by_name (message, "clicked");
      request_expand_toggle (self);
    }
}

static void
message_group_add_notification (MessageGroup      *self,
                                ShellNotification *notification)
{
  ClutterActor *message = CLUTTER_ACTOR (shell_notification_message_new (notification));
  gboolean urgent = is_critical (notification);
  gboolean had_urgent = message_group_get_has_urgent (self);
  gboolean was_expanded = message_group_get_expanded (self);
  ClutterActor *item;
  int index;

  g_hash_table_insert (self->messages, g_object_ref (notification), message);

  g_signal_connect_object (notification, "notify::urgency",
                           G_CALLBACK (on_urgency_changed), message, 0);
  if (urgent)
    self->n_urgent++;

  item = make_item (message);

  g_signal_connect_object (message, "key-focus-in",
                           G_CALLBACK (on_message_key_focus_in), self, 0);
  g_signal_connect_object (message, "expanded",
                           G_CALLBACK (on_message_expanded), self, 0);
  g_signal_connect_object (message, "close",
                           G_CALLBACK (on_message_close), self, 0);
  g_signal_connect_object (message, "clicked",
                           G_CALLBACK (on_message_clicked), self, 0);

  /* Below the top message, skip the cover */
  index = urgent ? 0 : self->n_urgent;
  if (index > 0)
    index += 1;

  clutter_actor_insert_child_at_index (CLUTTER_ACTOR (self), item, index);
  ensure_cover_position (self);
  update_stacked_messages_fade (self);

  shell_scale_layout_set_scaling_enabled (SHELL_SCALE_LAYOUT (clutter_actor_get_layout_manager (item)),
                                          self->expanded);

  /* The first message isn't animated: the whole group is */
  if (g_hash_table_size (self->messages) > 1)
    ease_scale (item, 1, NULL, NULL);
  else
    clutter_actor_set_scale (item, 1, 1);

  if (was_expanded != message_group_get_expanded (self))
    g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_EXPANDED]);
  if (had_urgent != message_group_get_has_urgent (self))
    g_object_notify_by_pspec (G_OBJECT (self), group_props[GROUP_PROP_HAS_URGENT]);
  g_signal_emit (self, group_signals[GROUP_NOTIFICATION_ADDED], 0);
}

typedef struct
{
  MessageGroup *group;
  ShellNotification *notification;
} RemoveData;

static void
on_group_item_removed (ClutterActor *item, gboolean finished, gpointer data)
{
  RemoveData *rd = data;
  MessageGroup *self = rd->group;

  if (finished)
    {
      if (self->focus_child && clutter_actor_contains (item, self->focus_child))
        self->focus_child = NULL;
      clutter_actor_destroy (item);
      g_hash_table_remove (self->messages, rd->notification);
      ensure_cover_position (self);
      update_stacked_messages_fade (self);

      if (g_hash_table_size (self->messages) == 1)
        request_expand_toggle (self);
    }

  g_object_unref (rd->notification);
  g_object_unref (rd->group);
  g_free (rd);
}

static void
message_group_remove_notification (MessageGroup      *self,
                                   ShellNotification *notification)
{
  ClutterActor *message = g_hash_table_lookup (self->messages, notification);
  ClutterActor *item;
  RemoveData *rd;

  if (!message)
    return;

  item = clutter_actor_get_parent (message);
  if (g_object_get_data (G_OBJECT (item), "removing"))
    return;

  if (is_critical (notification))
    self->n_urgent--;

  g_signal_handlers_disconnect_by_data (message, self);
  g_signal_handlers_disconnect_by_func (notification, on_urgency_changed, message);

  shell_scale_layout_set_scaling_enabled (SHELL_SCALE_LAYOUT (clutter_actor_get_layout_manager (item)),
                                          self->expanded);
  g_object_set_data (G_OBJECT (item), "removing", GINT_TO_POINTER (1));

  rd = g_new0 (RemoveData, 1);
  rd->group = g_object_ref (self);
  rd->notification = g_object_ref (notification);
  ease_scale (item, 0, on_group_item_removed, rd);
}

static void
message_group_paint (ClutterActor        *actor,
                     ClutterPaintContext *paint_context)
{
  /* Reversed, so the newest message (the first child) is on top */
  for (ClutterActor *child = clutter_actor_get_last_child (actor); child;
       child = clutter_actor_get_previous_sibling (child))
    clutter_actor_paint (child, paint_context);
}

static void
message_group_pick (ClutterActor       *actor,
                    ClutterPickContext *pick_context)
{
  for (ClutterActor *child = clutter_actor_get_last_child (actor); child;
       child = clutter_actor_get_previous_sibling (child))
    clutter_actor_pick (child, pick_context);
}

static void
message_group_map (ClutterActor *actor)
{
  MessageGroup *self = MESSAGE_GROUP (actor);
  GHashTableIter iter;
  gpointer notification;

  /* Shown means seen */
  g_hash_table_iter_init (&iter, self->messages);
  while (g_hash_table_iter_next (&iter, &notification, NULL))
    shell_notification_set_acknowledged (notification, TRUE);

  CLUTTER_ACTOR_CLASS (message_group_parent_class)->map (actor);
}

static GList *
message_group_get_focus_chain (StWidget *widget)
{
  MessageGroup *self = MESSAGE_GROUP (widget);
  ClutterActor *actor = CLUTTER_ACTOR (widget);
  GList *chain = NULL;

  if (!message_group_get_expanded (self))
    return g_list_prepend (NULL, clutter_actor_get_first_child (actor));

  for (ClutterActor *child = clutter_actor_get_last_child (actor); child;
       child = clutter_actor_get_previous_sibling (child))
    chain = g_list_prepend (chain, child);
  return chain;
}

static void
on_source_notification_added (MessageGroup      *self,
                              ShellNotification *notification)
{
  message_group_add_notification (self, notification);
}

static void
on_source_notification_removed (MessageGroup      *self,
                                ShellNotification *notification)
{
  message_group_remove_notification (self, notification);
}

static void
message_group_get_property (GObject    *object,
                            guint       prop_id,
                            GValue     *value,
                            GParamSpec *pspec)
{
  MessageGroup *self = MESSAGE_GROUP (object);

  switch (prop_id)
    {
    case GROUP_PROP_EXPANDED:
      g_value_set_boolean (value, message_group_get_expanded (self));
      break;
    case GROUP_PROP_HAS_URGENT:
      g_value_set_boolean (value, message_group_get_has_urgent (self));
      break;
    case GROUP_PROP_FOCUS_CHILD:
      g_value_set_object (value, self->focus_child);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
message_group_dispose (GObject *object)
{
  MessageGroup *self = MESSAGE_GROUP (object);

  if (self->source)
    g_signal_handlers_disconnect_by_data (self->source, self);
  g_clear_object (&self->source);
  self->focus_child = NULL;

  G_OBJECT_CLASS (message_group_parent_class)->dispose (object);
}

static void
message_group_finalize (GObject *object)
{
  MessageGroup *self = MESSAGE_GROUP (object);

  g_hash_table_unref (self->messages);

  G_OBJECT_CLASS (message_group_parent_class)->finalize (object);
}

static void
message_group_class_init (MessageGroupClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->get_property = message_group_get_property;
  object_class->dispose = message_group_dispose;
  object_class->finalize = message_group_finalize;
  actor_class->paint = message_group_paint;
  actor_class->pick = message_group_pick;
  actor_class->map = message_group_map;
  widget_class->get_focus_chain = message_group_get_focus_chain;

  group_props[GROUP_PROP_EXPANDED] =
    g_param_spec_boolean ("expanded", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  group_props[GROUP_PROP_HAS_URGENT] =
    g_param_spec_boolean ("has-urgent", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  group_props[GROUP_PROP_FOCUS_CHILD] =
    g_param_spec_object ("focus-child", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, GROUP_N_PROPS, group_props);

  group_signals[GROUP_NOTIFICATION_ADDED] =
    g_signal_new ("notification-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  group_signals[GROUP_EXPAND_TOGGLE_REQUESTED] =
    g_signal_new ("expand-toggle-requested", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
message_group_init (MessageGroup *self)
{
  self->messages = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
}

static MessageGroup *
message_group_new (ShellNotificationSource *source)
{
  ClutterAction *click = clutter_click_gesture_new ();
  MessageGroup *self;
  ClutterActor *title, *unexpand;
  GList *notifications;

  self = g_object_new (MESSAGE_TYPE_GROUP,
                       "style-class", "message-notification-group",
                       "x-expand", TRUE,
                       "reactive", TRUE,
                       NULL);
  self->source = g_object_ref (source);

  /* Covers the stacked messages so they don't get events */
  self->cover = g_object_new (ST_TYPE_WIDGET, "name", "cover", "reactive", TRUE, NULL);
  self->header = g_object_new (ST_TYPE_BOX_LAYOUT,
                               "style-class", "message-group-header",
                               "x-expand", TRUE,
                               "visible", FALSE,
                               NULL);

  self->layout = g_object_new (MESSAGE_TYPE_GROUP_EXPANDER_LAYOUT, NULL);
  self->layout->cover = self->cover;
  self->layout->header = self->header;
  clutter_actor_set_layout_manager (CLUTTER_ACTOR (self), CLUTTER_LAYOUT_MANAGER (self->layout));
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);
  g_signal_connect_swapped (click, "recognize", G_CALLBACK (request_expand_toggle), self);

  title = g_object_new (ST_TYPE_LABEL,
                        "style-class", "message-group-title",
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  g_object_bind_property (source, "title", title, "text", G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (self->header, title);

  unexpand = g_object_new (ST_TYPE_BUTTON,
                           "style-class", "message-collapse-button",
                           "icon-name", "group-collapse-symbolic",
                           "x-align", CLUTTER_ACTOR_ALIGN_END,
                           "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                           "x-expand", TRUE,
                           "y-expand", TRUE,
                           NULL);
  g_signal_connect_swapped (unexpand, "clicked", G_CALLBACK (request_expand_toggle), self);
  clutter_actor_add_child (self->header, unexpand);

  /* The cover stays second and the header last */
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->header);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->cover);

  g_signal_connect_object (source, "notification-added",
                           G_CALLBACK (on_source_notification_added), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (source, "notification-removed",
                           G_CALLBACK (on_source_notification_removed), self, G_CONNECT_SWAPPED);

  notifications = shell_notification_source_get_notifications (source);
  for (GList *l = notifications; l; l = l->next)
    message_group_add_notification (self, l->data);
  g_list_free (notifications);

  return self;
}

/* FadeEffect: fades the list's edges, and everything but a highlighted group */

#define MESSAGE_TYPE_FADE_EFFECT (message_fade_effect_get_type ())
G_DECLARE_FINAL_TYPE (MessageFadeEffect, message_fade_effect, MESSAGE, FADE_EFFECT,
                      ClutterShaderEffect)

struct _MessageFadeEffect
{
  ClutterShaderEffect parent_instance;

  StAdjustment *vadjustment;
  ClutterActor *highlight_actor;
  float fade_margin;
  float opacity;
};

G_DEFINE_FINAL_TYPE (MessageFadeEffect, message_fade_effect, CLUTTER_TYPE_SHADER_EFFECT)

enum
{
  FADE_PROP_0,
  FADE_PROP_FADE_MARGIN,
  FADE_PROP_OPACITY,
  FADE_PROP_HIGHLIGHT_ACTOR,
  FADE_N_PROPS
};

static GParamSpec *fade_props[FADE_N_PROPS];

static void
fade_effect_update_enabled (MessageFadeEffect *self)
{
  gboolean enabled = FALSE;

  if (self->vadjustment)
    {
      double upper, page_size;

      g_object_get (self->vadjustment, "upper", &upper, "page-size", &page_size, NULL);
      enabled = (upper > page_size && self->fade_margin > 0.0) || self->highlight_actor;
    }
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self), enabled);
}

static void
fade_effect_set_highlight_actor (MessageFadeEffect *self, ClutterActor *actor)
{
  if (self->highlight_actor == actor)
    return;

  g_set_weak_pointer (&self->highlight_actor, actor);
  clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
  fade_effect_update_enabled (self);
  g_object_notify_by_pspec (G_OBJECT (self), fade_props[FADE_PROP_HIGHLIGHT_ACTOR]);
}

static void
set_uniform (MessageFadeEffect *self, const char *name, float value)
{
  clutter_shader_effect_set_uniform (CLUTTER_SHADER_EFFECT (self), name, G_TYPE_FLOAT, 1, value);
}

static void
fade_effect_vadjustment_changed (MessageFadeEffect *self)
{
  ClutterActor *actor = clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self));
  StAdjustment *adjustment = NULL;

  if (actor)
    g_object_get (actor, "vadjustment", &adjustment, NULL);

  if (self->vadjustment == adjustment)
    {
      g_clear_object (&adjustment);
      return;
    }

  if (self->vadjustment)
    g_signal_handlers_disconnect_by_func (self->vadjustment, fade_effect_update_enabled, self);
  g_clear_object (&self->vadjustment);
  self->vadjustment = adjustment;
  if (adjustment)
    g_signal_connect_object (adjustment, "changed",
                             G_CALLBACK (fade_effect_update_enabled), self, G_CONNECT_SWAPPED);
  fade_effect_update_enabled (self);
}

static void
fade_effect_set_actor (ClutterActorMeta *meta, ClutterActor *actor)
{
  ClutterActor *old = clutter_actor_meta_get_actor (meta);

  if (old == actor)
    return;

  if (old)
    g_signal_handlers_disconnect_by_func (old, fade_effect_vadjustment_changed, meta);
  if (actor)
    g_signal_connect_object (actor, "notify::vadjustment",
                             G_CALLBACK (fade_effect_vadjustment_changed), meta, G_CONNECT_SWAPPED);

  CLUTTER_ACTOR_META_CLASS (message_fade_effect_parent_class)->set_actor (meta, actor);
  fade_effect_vadjustment_changed (MESSAGE_FADE_EFFECT (meta));
}

static void
fade_effect_paint_target (ClutterOffscreenEffect *effect,
                          ClutterPaintNode       *node,
                          ClutterPaintContext    *paint_context)
{
  MessageFadeEffect *self = MESSAGE_FADE_EFFECT (effect);
  ClutterActor *actor = clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self));
  double page_size, upper, value = 0;

  if (self->vadjustment)
    {
      g_object_get (self->vadjustment, "page-size", &page_size, "upper", &upper,
                    "value", &value, NULL);
    }
  else
    {
      page_size = upper = clutter_actor_get_height (actor);
    }

  if (self->highlight_actor)
    {
      graphene_point3d_t position = GRAPHENE_POINT3D_INIT (0, 0, 0);

      clutter_actor_apply_relative_transform_to_point (self->highlight_actor, actor,
                                                       &position, &position);
      set_uniform (self, "top_fade_position", position.y - value);
      set_uniform (self, "bottom_fade_position",
                   (position.y + clutter_actor_get_height (self->highlight_actor) - 1) - value);
    }
  else
    {
      set_uniform (self, "top_fade_position", 0.0);
      set_uniform (self, "bottom_fade_position", 0.0);
    }

  set_uniform (self, "height", page_size);
  set_uniform (self, "top_edge_fade", MIN (value, self->fade_margin));
  set_uniform (self, "bottom_edge_fade",
               page_size - MIN (upper - page_size - value, self->fade_margin));

  CLUTTER_OFFSCREEN_EFFECT_CLASS (message_fade_effect_parent_class)->paint_target (effect, node,
                                                                                   paint_context);
}

static CoglSnippet *
fade_effect_get_static_snippet (ClutterShaderEffect *effect)
{
  static const char *declarations =
    "uniform sampler2D tex;\n"
    "uniform float height;\n"
    "uniform float opacity;\n"
    "uniform float top_edge_fade;\n"
    "uniform float bottom_edge_fade;\n"
    "uniform float top_fade_position;\n"
    "uniform float bottom_fade_position;\n";
  static const char *source =
    "cogl_color_out = cogl_color_in * texture2D (tex, vec2 (cogl_tex_coord_in[0].xy));\n"
    "float fade_base = 300.0;\n"
    "float fade_height = 400.0;\n"
    "float y = height * cogl_tex_coord_in[0].y;\n"
    "float ratio = 1.0;\n"
    "if (y < top_fade_position && top_fade_position > 0.0) {\n"
    "  float edge1 = top_fade_position - fade_height;\n"
    "  float edge2 = top_fade_position;\n"
    "  ratio = (smoothstep (edge1, edge2 + fade_base, y) - 1.0) * opacity + 1.0;\n"
    "} else if (y > bottom_fade_position && bottom_fade_position < height) {\n"
    "  float edge1 = bottom_fade_position + fade_height;\n"
    "  float edge2 = bottom_fade_position;\n"
    "  ratio = (smoothstep (edge1, edge2 - fade_base, y) - 1.0) * opacity + 1.0;\n"
    "}\n"
    "if (top_edge_fade > 0.0)\n"
    "  ratio *= smoothstep (0.0, top_edge_fade, y);\n"
    "if (bottom_edge_fade > 0.0 && bottom_edge_fade < height)\n"
    "  ratio *= smoothstep (height, bottom_edge_fade, y);\n"
    "cogl_color_out *= ratio;\n";
  CoglSnippet *snippet = cogl_snippet_new (COGL_SNIPPET_HOOK_FRAGMENT, declarations, NULL);

  cogl_snippet_set_replace (snippet, source);
  return snippet;
}

static void
fade_effect_set_property (GObject      *object,
                          guint         prop_id,
                          const GValue *value,
                          GParamSpec   *pspec)
{
  MessageFadeEffect *self = MESSAGE_FADE_EFFECT (object);
  float v;

  switch (prop_id)
    {
    case FADE_PROP_FADE_MARGIN:
      v = g_value_get_float (value);
      if (v == self->fade_margin)
        return;
      self->fade_margin = v;
      clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
      fade_effect_update_enabled (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    case FADE_PROP_OPACITY:
      v = g_value_get_float (value);
      if (v == self->opacity)
        return;
      self->opacity = v;
      set_uniform (self, "opacity", v);
      clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
      g_object_notify_by_pspec (object, pspec);
      break;
    case FADE_PROP_HIGHLIGHT_ACTOR:
      fade_effect_set_highlight_actor (self, g_value_get_object (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
fade_effect_get_property (GObject    *object,
                          guint       prop_id,
                          GValue     *value,
                          GParamSpec *pspec)
{
  MessageFadeEffect *self = MESSAGE_FADE_EFFECT (object);

  switch (prop_id)
    {
    case FADE_PROP_FADE_MARGIN:
      g_value_set_float (value, self->fade_margin);
      break;
    case FADE_PROP_OPACITY:
      g_value_set_float (value, self->opacity);
      break;
    case FADE_PROP_HIGHLIGHT_ACTOR:
      g_value_set_object (value, self->highlight_actor);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
fade_effect_dispose (GObject *object)
{
  MessageFadeEffect *self = MESSAGE_FADE_EFFECT (object);

  if (self->vadjustment)
    g_signal_handlers_disconnect_by_func (self->vadjustment, fade_effect_update_enabled, self);
  g_clear_object (&self->vadjustment);
  g_clear_weak_pointer (&self->highlight_actor);

  G_OBJECT_CLASS (message_fade_effect_parent_class)->dispose (object);
}

static void
message_fade_effect_class_init (MessageFadeEffectClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorMetaClass *meta_class = CLUTTER_ACTOR_META_CLASS (klass);
  ClutterOffscreenEffectClass *offscreen_class = CLUTTER_OFFSCREEN_EFFECT_CLASS (klass);
  ClutterShaderEffectClass *shader_class = CLUTTER_SHADER_EFFECT_CLASS (klass);

  object_class->set_property = fade_effect_set_property;
  object_class->get_property = fade_effect_get_property;
  object_class->dispose = fade_effect_dispose;
  meta_class->set_actor = fade_effect_set_actor;
  offscreen_class->paint_target = fade_effect_paint_target;
  shader_class->get_static_snippet = fade_effect_get_static_snippet;

  fade_props[FADE_PROP_FADE_MARGIN] =
    g_param_spec_float ("fade-margin", NULL, NULL, 0, G_MAXFLOAT, 0,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  fade_props[FADE_PROP_OPACITY] =
    g_param_spec_float ("opacity", NULL, NULL, 0, 1, 0,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  fade_props[FADE_PROP_HIGHLIGHT_ACTOR] =
    g_param_spec_object ("highlight-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, FADE_N_PROPS, fade_props);
}

static void
message_fade_effect_init (MessageFadeEffect *self)
{
}

/* MessageViewLayout: the view's items in the order of its message list */

#define MESSAGE_TYPE_VIEW_LAYOUT (message_view_layout_get_type ())
G_DECLARE_FINAL_TYPE (MessageViewLayout, message_view_layout, MESSAGE, VIEW_LAYOUT,
                      ClutterLayoutManager)

struct _MessageViewLayout
{
  ClutterLayoutManager parent_instance;

  ClutterActor *overlay; /* weak */
};

G_DEFINE_FINAL_TYPE (MessageViewLayout, message_view_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

/* ShellMessageView */

struct _ShellMessageView
{
  StViewport parent_instance;

  GPtrArray *messages; /* ClutterActor: ShellMessage or MessageGroup */
  GHashTable *source_to_group;
  GHashTable *player_to_message;
  int n_urgent;
  ShellMprisSource *media_source;

  ClutterActor *overlay;
  MessageFadeEffect *fade;
  ClutterActor *expanded_group;
  guint expand_serial;
  guint highlight_serial;

  StAdjustment *scroll_view_adjustment;
  GBindingGroup *adj_binding;
  double adj_value_offset;
};

static void shell_message_view_scrollable_init (StScrollableInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellMessageView, shell_message_view, ST_TYPE_VIEWPORT,
                               G_IMPLEMENT_INTERFACE (ST_TYPE_SCROLLABLE,
                                                      shell_message_view_scrollable_init))

static StScrollableInterface *parent_scrollable_iface;

enum
{
  VIEW_PROP_0,
  VIEW_PROP_CAN_CLEAR,
  VIEW_PROP_EMPTY,
  VIEW_PROP_EXPANDED_GROUP,
  VIEW_N_PROPS
};

static GParamSpec *view_props[VIEW_N_PROPS];

enum
{
  VIEW_MESSAGE_FOCUSED,
  VIEW_N_SIGNALS
};

static guint view_signals[VIEW_N_SIGNALS];

static void
view_layout_get_preferred_width (ClutterLayoutManager *manager,
                                 ClutterActor         *container,
                                 float                 for_height,
                                 float                *min_p,
                                 float                *nat_p)
{
  float min = 0, nat = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      clutter_actor_get_preferred_width (child, for_height, &child_min, &child_nat);
      min = MAX (min, child_min);
      nat = MAX (nat, child_nat);
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static void
view_layout_get_preferred_height (ClutterLayoutManager *manager,
                                  ClutterActor         *container,
                                  float                 for_width,
                                  float                *min_p,
                                  float                *nat_p)
{
  float min = 0, nat = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      clutter_actor_get_preferred_height (child, for_width, &child_min, &child_nat);
      min += child_min;
      nat += child_nat;
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static void
view_layout_allocate (ClutterLayoutManager  *manager,
                      ClutterActor          *container,
                      const ClutterActorBox *allocation)
{
  MessageViewLayout *self = MESSAGE_VIEW_LAYOUT (manager);
  ShellMessageView *view = SHELL_MESSAGE_VIEW (container);
  ClutterActorBox box = *allocation;
  float width = box.x2 - box.x1;

  if (self->overlay && clutter_actor_is_visible (self->overlay))
    clutter_actor_allocate (self->overlay, &box);

  /* The message order, not the child order: the children are in paint
   * order, with the expanded group on top and the overlay below it. */
  for (guint i = 0; i < view->messages->len; i++)
    {
      ClutterActor *child = clutter_actor_get_parent (g_ptr_array_index (view->messages, i));
      float min;

      clutter_actor_get_preferred_height (child, width, &min, NULL);
      box.y2 = box.y1 + min;
      clutter_actor_allocate (child, &box);
      box.y1 = box.y2;
    }
}

static void
message_view_layout_class_init (MessageViewLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  layout_class->get_preferred_width = view_layout_get_preferred_width;
  layout_class->get_preferred_height = view_layout_get_preferred_height;
  layout_class->allocate = view_layout_allocate;
}

static void
message_view_layout_init (MessageViewLayout *self)
{
}

static gboolean
item_can_close (ClutterActor *message)
{
  if (SHELL_IS_MESSAGE (message))
    return shell_message_can_close (SHELL_MESSAGE (message));
  return TRUE;
}

static void
item_close (ClutterActor *message)
{
  if (SHELL_IS_MESSAGE (message))
    shell_message_close (SHELL_MESSAGE (message));
  else
    message_group_close (MESSAGE_GROUP (message));
}

gboolean
shell_message_view_get_empty (ShellMessageView *self)
{
  return self->messages->len == 0;
}

gboolean
shell_message_view_get_can_clear (ShellMessageView *self)
{
  for (guint i = 0; i < self->messages->len; i++)
    if (item_can_close (g_ptr_array_index (self->messages, i)))
      return TRUE;
  return FALSE;
}

/**
 * shell_message_view_get_expanded_group:
 *
 * Returns: (transfer none) (nullable): the expanded notification group
 */
ClutterActor *
shell_message_view_get_expanded_group (ShellMessageView *self)
{
  return self->expanded_group;
}

static void
notify_changes (ShellMessageView *self, gboolean was_empty, gboolean could_clear)
{
  if (was_empty != shell_message_view_get_empty (self))
    g_object_notify_by_pspec (G_OBJECT (self), view_props[VIEW_PROP_EMPTY]);
  if (could_clear != shell_message_view_get_can_clear (self))
    g_object_notify_by_pspec (G_OBJECT (self), view_props[VIEW_PROP_CAN_CLEAR]);
}

static void
on_message_focused (ShellMessageView *self, ClutterActor *message)
{
  if (message)
    g_signal_emit (self, view_signals[VIEW_MESSAGE_FOCUSED], 0, message);
}

static void
on_view_message_destroy (ClutterActor *message, ShellMessageView *self)
{
  /* Keep the list right even when the message goes away by itself */
  g_ptr_array_remove (self->messages, message);
}

static void
add_message_at_index (ShellMessageView *self, ClutterActor *message, guint index)
{
  gboolean was_empty = shell_message_view_get_empty (self);
  gboolean could_clear = shell_message_view_get_can_clear (self);
  ClutterActor *item;

  g_return_if_fail (!g_ptr_array_find (self->messages, message, NULL));

  item = make_item (message);
  g_signal_connect_object (message, "key-focus-in",
                           G_CALLBACK (on_message_focused), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (message, "destroy",
                           G_CALLBACK (on_view_message_destroy), self, 0);

  clutter_actor_add_child (CLUTTER_ACTOR (self), item);
  g_ptr_array_insert (self->messages, MIN (index, self->messages->len), message);

  notify_changes (self, was_empty, could_clear);
  ease_scale (item, 1, NULL, NULL);
}

typedef struct
{
  ShellMessageView *view;
  ClutterActor *message;
  guint index;
} ViewMoveData;

static void
on_view_move_shrunk (ClutterActor *item, gboolean finished, gpointer data)
{
  ViewMoveData *md = data;
  ShellMessageView *self = md->view;
  guint index;

  if (finished && g_ptr_array_find (self->messages, md->message, &index))
    {
      g_ptr_array_remove_index (self->messages, index);
      g_ptr_array_insert (self->messages, MIN (md->index, self->messages->len), md->message);
      clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
      ease_scale (item, 1, NULL, NULL);
    }
  g_free (md);
}

static void
move_message (ShellMessageView *self, ClutterActor *message, guint index)
{
  ClutterActor *item = clutter_actor_get_parent (message);
  ViewMoveData *md;
  guint current;

  if (!g_ptr_array_find (self->messages, message, &current))
    {
      g_warning ("Impossible to move untracked message");
      return;
    }
  if (current == index || g_object_get_data (G_OBJECT (item), "removing"))
    return;

  md = g_new0 (ViewMoveData, 1);
  md->view = self;
  md->message = message;
  md->index = index;
  ease_scale (item, 0, on_view_move_shrunk, md);
}

static void
on_view_item_removed (ClutterActor *item, gboolean finished, gpointer data)
{
  ShellMessageView *self = data;
  ClutterActor *message = st_bin_get_child (ST_BIN (item));
  gboolean was_empty, could_clear;
  guint index;

  if (!finished)
    return;

  was_empty = shell_message_view_get_empty (self);
  could_clear = shell_message_view_get_can_clear (self);

  if (message && clutter_actor_has_key_focus (message) &&
      g_ptr_array_find (self->messages, message, &index))
    {
      ClutterActor *next = NULL;

      if (index + 1 < self->messages->len)
        next = g_ptr_array_index (self->messages, index + 1);
      else if (index > 0)
        next = g_ptr_array_index (self->messages, index - 1);
      clutter_actor_grab_key_focus (next ? next : CLUTTER_ACTOR (self));
    }

  /* The message leaves the list in its destroy handler */
  clutter_actor_destroy (item);
  notify_changes (self, was_empty, could_clear);
}

static void
remove_message (ShellMessageView *self, ClutterActor *message)
{
  ClutterActor *item;

  if (!g_ptr_array_find (self->messages, message, NULL))
    {
      g_warning ("Impossible to remove untracked message");
      return;
    }

  item = clutter_actor_get_parent (message);
  g_object_set_data (G_OBJECT (item), "removing", GINT_TO_POINTER (1));
  ease_scale (item, 0, on_view_item_removed, self);
}

static void
on_clear_slid_out (ClutterActor *item, gboolean finished, gpointer data)
{
  ClutterActor *message = st_bin_get_child (ST_BIN (item));

  if (finished && message)
    item_close (message);
}

void
shell_message_view_clear (ShellMessageView *self)
{
  g_autoptr (GPtrArray) messages = g_ptr_array_new ();
  guint delay;

  for (guint i = 0; i < self->messages->len; i++)
    if (item_can_close (g_ptr_array_index (self->messages, i)))
      g_ptr_array_add (messages, g_ptr_array_index (self->messages, i));

  /* A few messages can just zoom out */
  if (messages->len < 2)
    {
      for (guint i = 0; i < messages->len; i++)
        item_close (g_ptr_array_index (messages, i));
      return;
    }

  /* Otherwise they slide out one by one, then zoom out "off-screen" to
   * shrink the list smoothly */
  delay = MESSAGE_ANIMATION_TIME / MAX (messages->len, 5);
  for (guint i = 0; i < messages->len; i++)
    {
      ClutterActor *item = clutter_actor_get_parent (g_ptr_array_index (messages, i));
      g_auto (GValue) x = G_VALUE_INIT;
      g_auto (GValue) opacity = G_VALUE_INIT;

      g_value_init (&x, G_TYPE_FLOAT);
      g_value_set_float (&x, clutter_actor_get_width (CLUTTER_ACTOR (self)));
      g_value_init (&opacity, G_TYPE_UINT);
      g_value_set_uint (&opacity, 0);
      shell_ease_property_full (item, "opacity", &opacity, MESSAGE_ANIMATION_TIME, i * delay,
                                FALSE, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_property_full (item, "translation-x", &x, MESSAGE_ANIMATION_TIME, i * delay,
                                FALSE, CLUTTER_EASE_OUT_QUAD, on_clear_slid_out, NULL);
    }
}

/* Groups */

static void
scroll_to_expanded_group (ShellMessageView *self)
{
  MessageGroup *group = MESSAGE_GROUP (self->expanded_group);
  graphene_point3d_t position = GRAPHENE_POINT3D_INIT (0, 0, 0);
  StAdjustment *vadjustment = NULL;
  double page_size, value;

  if (!group)
    return;

  g_object_get (self, "vadjustment", &vadjustment, NULL);
  if (!vadjustment)
    return;

  /* Center the expanded group in the available space */
  clutter_actor_apply_relative_transform_to_point (CLUTTER_ACTOR (group), CLUTTER_ACTOR (self),
                                                   &position, &position);
  g_object_get (vadjustment, "page-size", &page_size, NULL);
  value = MIN (position.y,
               position.y + message_group_get_expanded_height (group) / 2 - page_size / 2);
  shell_ease_adjustment (vadjustment, value, GROUP_EXPANSION_TIME, CLUTTER_EASE_OUT_QUAD);
  g_object_unref (vadjustment);
}

static void
highlight_group (ShellMessageView *self, ClutterActor *group)
{
  g_auto (GValue) v = G_VALUE_INIT;

  self->highlight_serial++;
  g_object_set (self->fade, "opacity", 0.0f, NULL);
  fade_effect_set_highlight_actor (self->fade, group);
  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, 1.0);
  shell_ease_property (CLUTTER_ACTOR (self), "@effects.highlight.opacity", &v,
                       MESSAGE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_unhighlighted (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (actor);

  if (GPOINTER_TO_UINT (data) == self->highlight_serial)
    fade_effect_set_highlight_actor (self->fade, NULL);
}

static void
unhighlight_group (ShellMessageView *self)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, 0.0);
  shell_ease_property (CLUTTER_ACTOR (self), "@effects.highlight.opacity", &v,
                       MESSAGE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                       on_unhighlighted, GUINT_TO_POINTER (++self->highlight_serial));
}

static void
finish_set_expanded_group (ShellMessageView *self)
{
  ClutterActor *group = self->expanded_group;

  if (group)
    {
      ClutterActor *item = clutter_actor_get_parent (group);

      /* The overlay sits right below the expanded group */
      clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (self), item, NULL);
      clutter_actor_set_child_below_sibling (CLUTTER_ACTOR (self), self->overlay, item);
      clutter_actor_show (self->overlay);
      scroll_to_expanded_group (self);

      highlight_group (self, group);
      message_group_expand (MESSAGE_GROUP (group));
    }
  else
    {
      clutter_actor_hide (self->overlay);
    }
}

static void
on_prev_group_collapsed (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellMessageView *self = g_object_get_data (G_OBJECT (actor), "message-view");

  /* Only the latest change goes on */
  if (self && GPOINTER_TO_UINT (data) == self->expand_serial)
    finish_set_expanded_group (self);
}

static void
set_expanded_group (ShellMessageView *self, ClutterActor *group)
{
  ClutterActor *prev = self->expanded_group;

  if (prev == group)
    return;

  self->expanded_group = group;
  self->expand_serial++;
  g_object_notify_by_pspec (G_OBJECT (self), view_props[VIEW_PROP_EXPANDED_GROUP]);

  /* The previous group collapses first */
  if (prev)
    {
      unhighlight_group (self);
      message_group_collapse (MESSAGE_GROUP (prev), on_prev_group_collapsed,
                              GUINT_TO_POINTER (self->expand_serial));
    }
  else
    {
      finish_set_expanded_group (self);
    }
}

void
shell_message_view_collapse (ShellMessageView *self)
{
  set_expanded_group (self, NULL);
}

static guint
group_index (ShellMessageView *self, MessageGroup *group)
{
  return g_hash_table_size (self->player_to_message) +
         (message_group_get_has_urgent (group) ? 0 : self->n_urgent);
}

static void
on_group_focus_child (MessageGroup *group, GParamSpec *pspec, ShellMessageView *self)
{
  on_message_focused (self, group->focus_child);
}

static void
on_group_expand_toggle (MessageGroup *group, ShellMessageView *self)
{
  if (message_group_get_expanded (group))
    set_expanded_group (self, NULL);
  else
    set_expanded_group (self, CLUTTER_ACTOR (group));
}

static void
on_group_has_urgent (MessageGroup *group, GParamSpec *pspec, ShellMessageView *self)
{
  if (message_group_get_has_urgent (group))
    self->n_urgent++;
  else
    self->n_urgent--;

  move_message (self, CLUTTER_ACTOR (group), group_index (self, group));
}

static void
on_group_notification_added (MessageGroup *group, ShellMessageView *self)
{
  move_message (self, CLUTTER_ACTOR (group), group_index (self, group));
}

static void
add_notification_source (ShellMessageView *self, ShellNotificationSource *source)
{
  MessageGroup *group;

  if (g_hash_table_contains (self->source_to_group, source))
    return;

  group = message_group_new (source);
  g_object_set_data (G_OBJECT (group), "message-view", self);
  g_hash_table_insert (self->source_to_group, source, group);

  g_signal_connect_object (group, "notify::focus-child",
                           G_CALLBACK (on_group_focus_child), self, 0);
  g_signal_connect_object (group, "expand-toggle-requested",
                           G_CALLBACK (on_group_expand_toggle), self, 0);
  g_signal_connect_object (group, "notify::has-urgent",
                           G_CALLBACK (on_group_has_urgent), self, 0);
  g_signal_connect_object (group, "notification-added",
                           G_CALLBACK (on_group_notification_added), self, 0);

  if (message_group_get_has_urgent (group))
    self->n_urgent++;

  add_message_at_index (self, CLUTTER_ACTOR (group), group_index (self, group));
}

static void
remove_notification_source (ShellMessageView *self, ShellNotificationSource *source)
{
  MessageGroup *group = g_hash_table_lookup (self->source_to_group, source);

  if (!group)
    return;

  if (self->expanded_group == CLUTTER_ACTOR (group))
    {
      self->expanded_group = NULL;
      self->expand_serial++;
      unhighlight_group (self);
      clutter_actor_hide (self->overlay);
      g_object_notify_by_pspec (G_OBJECT (self), view_props[VIEW_PROP_EXPANDED_GROUP]);
    }

  g_signal_handlers_disconnect_by_func (group, on_group_focus_child, self);
  g_signal_handlers_disconnect_by_func (group, on_group_expand_toggle, self);
  g_signal_handlers_disconnect_by_func (group, on_group_has_urgent, self);
  g_signal_handlers_disconnect_by_func (group, on_group_notification_added, self);
  /* Read the group before removing it: an unmapped list removes at once
   * and the group is freed inside remove_message() */
  if (message_group_get_has_urgent (group))
    self->n_urgent--;
  g_hash_table_remove (self->source_to_group, source);
  remove_message (self, CLUTTER_ACTOR (group));
}

static void
add_player (ShellMessageView *self, ShellMprisPlayer *player)
{
  ClutterActor *message = CLUTTER_ACTOR (shell_media_message_new (player));

  g_hash_table_insert (self->player_to_message, player, message);
  add_message_at_index (self, message, 0);
}

static void
remove_player (ShellMessageView *self, ShellMprisPlayer *player)
{
  ClutterActor *message = g_hash_table_lookup (self->player_to_message, player);

  if (!message)
    return;

  remove_message (self, message);
  g_hash_table_remove (self->player_to_message, player);
}

/* Scrolling: while a group is expanded, scrolling stays within it, so the
 * view's own adjustment is decoupled from the scroll view's. */

static gboolean
internal_to_external_value (GBinding     *binding,
                            const GValue *from,
                            GValue       *to,
                            gpointer      data)
{
  ShellMessageView *self = data;

  g_value_set_double (to, g_value_get_double (from) - self->adj_value_offset);
  return TRUE;
}

static gboolean
external_to_internal_value (GBinding     *binding,
                            const GValue *from,
                            GValue       *to,
                            gpointer      data)
{
  ShellMessageView *self = data;

  g_value_set_double (to, g_value_get_double (from) + self->adj_value_offset);
  return TRUE;
}

static void
message_view_set_adjustments (StScrollable *scrollable,
                              StAdjustment *hadjustment,
                              StAdjustment *vadjustment)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (scrollable);
  StAdjustment *internal = NULL;

  g_clear_object (&self->adj_binding);
  g_clear_object (&self->scroll_view_adjustment);
  self->adj_value_offset = 0;

  if (vadjustment)
    {
      internal = st_adjustment_new (st_adjustment_get_actor (vadjustment), 0, 0, 0, 0, 0, 0);
      self->scroll_view_adjustment = g_object_ref (vadjustment);

      self->adj_binding = g_binding_group_new ();
      g_binding_group_bind (self->adj_binding, "lower", vadjustment, "lower", G_BINDING_SYNC_CREATE);
      g_binding_group_bind (self->adj_binding, "upper", vadjustment, "upper", G_BINDING_SYNC_CREATE);
      g_binding_group_bind (self->adj_binding, "step-increment", vadjustment, "step-increment",
                            G_BINDING_SYNC_CREATE);
      g_binding_group_bind (self->adj_binding, "page-increment", vadjustment, "page-increment",
                            G_BINDING_SYNC_CREATE);
      g_binding_group_bind (self->adj_binding, "page-size", vadjustment, "page-size",
                            G_BINDING_SYNC_CREATE);
      g_binding_group_set_source (self->adj_binding, internal);

      g_object_bind_property_full (internal, "value", vadjustment, "value",
                                   G_BINDING_BIDIRECTIONAL,
                                   internal_to_external_value, external_to_internal_value,
                                   self, NULL);
    }

  parent_scrollable_iface->set_adjustments (scrollable, hadjustment, internal);
  g_clear_object (&internal);
}

static void
message_view_get_adjustments (StScrollable  *scrollable,
                              StAdjustment **hadjustment,
                              StAdjustment **vadjustment)
{
  parent_scrollable_iface->get_adjustments (scrollable, hadjustment, vadjustment);
}

static void
shell_message_view_scrollable_init (StScrollableInterface *iface)
{
  parent_scrollable_iface = g_type_interface_peek_parent (iface);
  iface->set_adjustments = message_view_set_adjustments;
  iface->get_adjustments = message_view_get_adjustments;
}

static void
shell_message_view_allocate (ClutterActor          *actor,
                             const ClutterActorBox *box)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (actor);
  StAdjustment *vadjustment = NULL;
  ClutterActor *group = self->expanded_group;
  double prev_upper, prev_offset = self->adj_value_offset;

  g_object_get (self, "vadjustment", &vadjustment, NULL);
  if (!vadjustment || !self->adj_binding)
    {
      g_clear_object (&vadjustment);
      CLUTTER_ACTOR_CLASS (shell_message_view_parent_class)->allocate (actor, box);
      return;
    }

  g_object_freeze_notify (G_OBJECT (vadjustment));
  g_object_get (vadjustment, "upper", &prev_upper, NULL);

  CLUTTER_ACTOR_CLASS (shell_message_view_parent_class)->allocate (actor, box);

  if (group)
    {
      graphene_point3d_t position = GRAPHENE_POINT3D_INIT (0, 0, 0);
      double page_height, upper;
      float group_height;

      g_binding_group_set_source (self->adj_binding, NULL);

      g_object_get (vadjustment, "page-size", &page_height, NULL);
      clutter_actor_apply_relative_transform_to_point (group, actor, &position, &position);
      clutter_actor_get_preferred_height (group, box->x2 - box->x1, &group_height, NULL);

      self->adj_value_offset = MAX (0, position.y - EXPANDED_GROUP_OVERSHOT_HEIGHT);

      /* Scrolling covers the expanded group plus a bit */
      g_object_freeze_notify (G_OBJECT (self->scroll_view_adjustment));
      g_object_set (self->scroll_view_adjustment,
                    "upper", MAX (group_height + EXPANDED_GROUP_OVERSHOT_HEIGHT * 2, page_height),
                    "step-increment", page_height / 6,
                    "page-increment", page_height - page_height / 6,
                    "page-size", page_height,
                    NULL);
      g_object_thaw_notify (G_OBJECT (self->scroll_view_adjustment));

      /* Keep the group in place when messages are added above it */
      g_object_get (vadjustment, "upper", &upper, NULL);
      if (self->adj_value_offset > prev_offset && upper - prev_upper > 0)
        st_adjustment_set_value (vadjustment,
                                 st_adjustment_get_value (vadjustment) + upper - prev_upper);
    }
  else
    {
      g_autoptr (GObject) source = g_binding_group_dup_source (self->adj_binding);

      if (!source)
        {
          self->adj_value_offset = 0;
          g_binding_group_set_source (self->adj_binding, vadjustment);
          /* The value changed indirectly */
          g_object_notify (G_OBJECT (vadjustment), "value");
        }
    }

  g_object_thaw_notify (G_OBJECT (vadjustment));
  g_object_unref (vadjustment);
}

static void
shell_message_view_style_changed (StWidget *widget)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (widget);
  StThemeNode *node = st_widget_get_theme_node (widget);
  double fade_offset = 0;

  /* Not the scroll view's fade: highlighting needs more control */
  st_theme_node_lookup_length (node, "-st-vfade-offset", FALSE, &fade_offset);
  g_object_set (self->fade, "fade-margin", (float) fade_offset, NULL);

  ST_WIDGET_CLASS (shell_message_view_parent_class)->style_changed (widget);
}

static GList *
shell_message_view_get_focus_chain (StWidget *widget)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (widget);
  GList *chain = NULL;

  if (self->expanded_group)
    return g_list_prepend (NULL, self->expanded_group);

  for (int i = self->messages->len - 1; i >= 0; i--)
    {
      ClutterActor *message = g_ptr_array_index (self->messages, i);

      if (clutter_actor_is_visible (message))
        chain = g_list_prepend (chain, clutter_actor_get_parent (message));
    }
  return chain;
}

static void
shell_message_view_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (object);

  switch (prop_id)
    {
    case VIEW_PROP_CAN_CLEAR:
      g_value_set_boolean (value, shell_message_view_get_can_clear (self));
      break;
    case VIEW_PROP_EMPTY:
      g_value_set_boolean (value, shell_message_view_get_empty (self));
      break;
    case VIEW_PROP_EXPANDED_GROUP:
      g_value_set_object (value, self->expanded_group);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_view_dispose (GObject *object)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (object);

  if (self->media_source)
    g_signal_handlers_disconnect_by_data (self->media_source, self);
  g_clear_object (&self->media_source);
  g_signal_handlers_disconnect_by_data (shell_notification_manager_get_default (), self);
  g_clear_object (&self->adj_binding);
  g_clear_object (&self->scroll_view_adjustment);
  self->expanded_group = NULL;

  G_OBJECT_CLASS (shell_message_view_parent_class)->dispose (object);
}

static void
shell_message_view_finalize (GObject *object)
{
  ShellMessageView *self = SHELL_MESSAGE_VIEW (object);

  g_ptr_array_unref (self->messages);
  g_hash_table_unref (self->source_to_group);
  g_hash_table_unref (self->player_to_message);

  G_OBJECT_CLASS (shell_message_view_parent_class)->finalize (object);
}

static void
shell_message_view_class_init (ShellMessageViewClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->get_property = shell_message_view_get_property;
  object_class->dispose = shell_message_view_dispose;
  object_class->finalize = shell_message_view_finalize;
  actor_class->allocate = shell_message_view_allocate;
  widget_class->style_changed = shell_message_view_style_changed;
  widget_class->get_focus_chain = shell_message_view_get_focus_chain;

  view_props[VIEW_PROP_CAN_CLEAR] =
    g_param_spec_boolean ("can-clear", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  view_props[VIEW_PROP_EMPTY] =
    g_param_spec_boolean ("empty", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  view_props[VIEW_PROP_EXPANDED_GROUP] =
    g_param_spec_object ("expanded-group", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, VIEW_N_PROPS, view_props);

  view_signals[VIEW_MESSAGE_FOCUSED] =
    g_signal_new ("message-focused", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, CLUTTER_TYPE_ACTOR);
}

static void
shell_message_view_init (ShellMessageView *self)
{
  self->messages = g_ptr_array_new ();
  self->source_to_group = g_hash_table_new (NULL, NULL);
  self->player_to_message = g_hash_table_new (NULL, NULL);
}

/**
 * shell_message_view_new:
 *
 * Returns: (transfer floating): the list of media players and notifications
 */
ShellMessageView *
shell_message_view_new (void)
{
  ShellNotificationManager *manager = shell_notification_manager_get_default ();
  MessageViewLayout *layout = g_object_new (MESSAGE_TYPE_VIEW_LAYOUT, NULL);
  ShellMessageView *self;
  GList *list;

  self = g_object_new (SHELL_TYPE_MESSAGE_VIEW,
                       "style-class", "message-view",
                       "layout-manager", layout,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       NULL);

  self->fade = g_object_new (MESSAGE_TYPE_FADE_EFFECT, NULL);
  clutter_actor_add_effect_with_name (CLUTTER_ACTOR (self), "highlight", CLUTTER_EFFECT (self->fade));

  /* Below the expanded group, blocks the other messages */
  self->overlay = g_object_new (CLUTTER_TYPE_ACTOR, "reactive", TRUE, "name", "overlay",
                                "visible", FALSE, NULL);
  layout->overlay = self->overlay;
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->overlay);

  self->media_source = shell_mpris_source_new ();
  g_signal_connect_object (self->media_source, "player-added",
                           G_CALLBACK (add_player), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->media_source, "player-removed",
                           G_CALLBACK (remove_player), self, G_CONNECT_SWAPPED);
  list = shell_mpris_source_get_players (self->media_source);
  for (GList *l = list; l; l = l->next)
    add_player (self, l->data);
  g_list_free (list);

  g_signal_connect_object (manager, "source-added",
                           G_CALLBACK (add_notification_source), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (manager, "source-removed",
                           G_CALLBACK (remove_notification_source), self, G_CONNECT_SWAPPED);
  list = shell_notification_manager_get_sources (manager);
  for (GList *l = list; l; l = l->next)
    add_notification_source (self, l->data);
  g_list_free (list);

  return self;
}

/* ShellCalendarMessageList: the view plus a placeholder and a Clear button */

struct _ShellCalendarMessageList
{
  StWidget parent_instance;

  ClutterActor *placeholder;
  ShellMessageView *view;
  StScrollView *scroll_view;
  ClutterActor *clear_button;
  ClutterAction *click_gesture;
  ClutterAction *key_controller;
  ClutterActor *capture_container;
};

G_DEFINE_FINAL_TYPE (ShellCalendarMessageList, shell_calendar_message_list, ST_TYPE_WIDGET)

static void
on_view_message_focused (ShellCalendarMessageList *self, ClutterActor *message)
{
  shell_ensure_actor_visible_in_scroll_view (self->scroll_view, message);
}

static gboolean
on_click_may_recognize (ClutterGesture           *gesture,
                        ShellCalendarMessageList *self)
{
  const ClutterEvent *event = clutter_gesture_get_point_event (gesture, 0);
  ClutterActor *group = self->view->expanded_group;
  ClutterActor *target;
  gboolean on_scrollbar;

  if (!event || !group)
    return FALSE;

  target = clutter_stage_get_event_actor (shell_global_get_stage (shell_global_get ()), event);
  on_scrollbar = clutter_actor_contains (CLUTTER_ACTOR (self->scroll_view), target) &&
                 !clutter_actor_contains (CLUTTER_ACTOR (self->view), target);

  /* Clicks outside the expanded group collapse it */
  return !clutter_actor_contains (group, target) && !on_scrollbar;
}

static gboolean
on_key_press (ClutterKeyController     *controller,
              ShellCalendarMessageList *self)
{
  uint32_t symbol = 0;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (symbol == CLUTTER_KEY_Escape)
    {
      shell_message_view_collapse (self->view);
      return CLUTTER_EVENT_STOP;
    }
  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_expanded_group_changed (ShellCalendarMessageList *self)
{
  gboolean enabled = self->view->expanded_group != NULL;

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->click_gesture), enabled);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->key_controller), enabled);
}

static void
shell_calendar_message_list_dispose (GObject *object)
{
  ShellCalendarMessageList *self = SHELL_CALENDAR_MESSAGE_LIST (object);

  shell_calendar_message_list_set_capture_container (self, NULL);
  g_clear_object (&self->click_gesture);
  g_clear_object (&self->key_controller);

  G_OBJECT_CLASS (shell_calendar_message_list_parent_class)->dispose (object);
}

static void
shell_calendar_message_list_class_init (ShellCalendarMessageListClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_calendar_message_list_dispose;
}

static void
shell_calendar_message_list_init (ShellCalendarMessageList *self)
{
  ClutterActor *box, *hbox, *label;

  self->placeholder = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "message-list-placeholder",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    NULL);
  clutter_actor_add_child (self->placeholder,
                           g_object_new (ST_TYPE_ICON, "icon-name", "no-notifications-symbolic", NULL));
  label = g_object_new (ST_TYPE_LABEL,
                        "text", _("No Notifications"),
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (self->placeholder, label);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->placeholder);

  box = g_object_new (ST_TYPE_BOX_LAYOUT,
                      "orientation", CLUTTER_ORIENTATION_VERTICAL,
                      "x-expand", TRUE,
                      "y-expand", TRUE,
                      NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), box);

  self->view = shell_message_view_new ();
  self->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW,
                                    "overlay-scrollbars", TRUE,
                                    "x-expand", TRUE,
                                    "y-expand", TRUE,
                                    "child", self->view,
                                    NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->scroll_view));

  hbox = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "message-list-controls", NULL);
  clutter_actor_add_child (box, hbox);

  self->clear_button = g_object_new (ST_TYPE_BUTTON,
                                     "style-class", "message-list-clear-button button",
                                     "label", _("Clear"),
                                     "can-focus", TRUE,
                                     "x-expand", TRUE,
                                     "x-align", CLUTTER_ACTOR_ALIGN_START,
                                     "accessible-name", C_("action", "Clear all notifications"),
                                     NULL);
  g_signal_connect_swapped (self->clear_button, "clicked",
                            G_CALLBACK (shell_message_view_clear), self->view);
  clutter_actor_add_child (hbox, self->clear_button);

  g_object_bind_property (self->placeholder, "visible", self->clear_button, "visible",
                          G_BINDING_INVERT_BOOLEAN);
  g_signal_connect_object (self->view, "message-focused",
                           G_CALLBACK (on_view_message_focused), self, G_CONNECT_SWAPPED);
  g_object_bind_property (self->view, "empty", self->placeholder, "visible", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->view, "can-clear", self->clear_button, "reactive",
                          G_BINDING_SYNC_CREATE);

  self->click_gesture = g_object_ref_sink (clutter_click_gesture_new ());
  g_signal_connect (self->click_gesture, "may-recognize",
                    G_CALLBACK (on_click_may_recognize), self);
  g_signal_connect_swapped (self->click_gesture, "recognize",
                            G_CALLBACK (shell_message_view_collapse), self->view);

  self->key_controller = g_object_ref_sink (clutter_key_controller_new (NULL));
  g_signal_connect (self->key_controller, "key-press", G_CALLBACK (on_key_press), self);

  g_signal_connect_object (self->view, "notify::expanded-group",
                           G_CALLBACK (on_expanded_group_changed), self, G_CONNECT_SWAPPED);
  on_expanded_group_changed (self);
}

/**
 * shell_calendar_message_list_new:
 *
 * Returns: (transfer floating): the calendar menu's notification list
 */
ShellCalendarMessageList *
shell_calendar_message_list_new (void)
{
  return g_object_new (SHELL_TYPE_CALENDAR_MESSAGE_LIST,
                       "style-class", "message-list",
                       "layout-manager", clutter_bin_layout_new (),
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       NULL);
}

/**
 * shell_calendar_message_list_set_capture_container:
 * @container: (nullable): the menu holding the list
 *
 * Clicks anywhere in @container outside an expanded group, and Escape,
 * collapse the group.
 */
void
shell_calendar_message_list_set_capture_container (ShellCalendarMessageList *self,
                                                   ClutterActor             *container)
{
  if (container == self->capture_container)
    return;

  if (self->capture_container)
    {
      /* The container drops its actions itself when it's destroyed */
      if (clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self->click_gesture)) == self->capture_container)
        clutter_actor_remove_action (self->capture_container, self->click_gesture);
      if (clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self->key_controller)) == self->capture_container)
        clutter_actor_remove_action (self->capture_container, self->key_controller);
      g_clear_weak_pointer (&self->capture_container);
    }

  if (container)
    {
      g_set_weak_pointer (&self->capture_container, container);
      clutter_actor_add_action_full (container, "calendar-close-expanded-group-click",
                                     CLUTTER_PHASE_CAPTURE, self->click_gesture);
      clutter_actor_add_action_full (container, "calendar-close-expanded-group-key",
                                     CLUTTER_PHASE_CAPTURE, self->key_controller);
    }
}
