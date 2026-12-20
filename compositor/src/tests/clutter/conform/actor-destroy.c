#include <clutter/clutter.h>

#include "tests/clutter-test-utils.h"

#define TEST_TYPE_DESTROY (test_destroy_get_type ())
G_DECLARE_FINAL_TYPE (TestDestroy, test_destroy, TEST, DESTROY, ClutterActor)

struct _TestDestroy
{
  ClutterActor parent_instance;

  gboolean destroyed;

  ClutterActor *bg;
  ClutterActor *label;
};

G_DEFINE_TYPE (TestDestroy, test_destroy, CLUTTER_TYPE_ACTOR)

static void
test_destroy_destroy (ClutterActor *self)
{
  TestDestroy *test = TEST_DESTROY (self);
  GList *children;

  if (test->destroyed)
    return;

  test->destroyed = TRUE;

  children = clutter_actor_get_children (self);
  g_assert_cmpuint (g_list_length (children), ==, 3);
  g_list_free (children);

  if (test->bg != NULL)
    {
      if (!g_test_quiet ())
        g_print ("Destroying '%s' (type:%s)\n",
                 clutter_actor_get_name (test->bg),
                 G_OBJECT_TYPE_NAME (test->bg));

      clutter_actor_destroy (test->bg);
      test->bg = NULL;
    }

  if (test->label != NULL)
    {
      if (!g_test_quiet ())
        g_print ("Destroying '%s' (type:%s)\n",
                 clutter_actor_get_name (test->label),
                 G_OBJECT_TYPE_NAME (test->label));

      clutter_actor_destroy (test->label);
      test->label = NULL;
    }

  children = clutter_actor_get_children (self);
  g_assert_cmpuint (g_list_length (children), ==, 1);
  g_list_free (children);

  if (CLUTTER_ACTOR_CLASS (test_destroy_parent_class)->destroy)
    CLUTTER_ACTOR_CLASS (test_destroy_parent_class)->destroy (self);

  children = clutter_actor_get_children (self);
  g_assert_null (children);
  g_list_free (children);
}

static void
test_destroy_class_init (TestDestroyClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->destroy = test_destroy_destroy;
}

static void
test_destroy_init (TestDestroy *self)
{
  self->bg = clutter_actor_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->bg);
  clutter_actor_set_name (self->bg, "Background");

  self->label = clutter_actor_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->label);
  clutter_actor_set_name (self->label, "Label");
}

static void
on_destroy (ClutterActor *actor,
            gpointer      data)
{
  gboolean *destroy_called = data;

  g_assert_true (CLUTTER_IS_ACTOR (clutter_actor_get_parent (actor)));

  *destroy_called = TRUE;
}

static void
on_parent_set (ClutterActor *actor,
               ClutterActor *old_parent,
               gpointer      data)
{
  gboolean *parent_set_called = data;

  *parent_set_called = TRUE;
}

static void
on_notify (ClutterActor *actor,
           ClutterActor *old_parent,
           gpointer      data)
{
  gboolean *property_changed = data;

  *property_changed = TRUE;
}

static void
actor_destruction (void)
{
  ClutterActor *test;
  ClutterActor *child;
  g_autoptr (ClutterActor) to_cleanup = NULL;
  gboolean destroy_called = FALSE;
  gboolean parent_set_called = FALSE;
  gboolean property_changed = FALSE;

  test = g_object_new (TEST_TYPE_DESTROY, NULL);
  g_object_ref_sink (test);
  to_cleanup = test;

  child = clutter_actor_new ();

  g_object_add_weak_pointer (G_OBJECT (test), (gpointer *) &test);
  g_object_add_weak_pointer (G_OBJECT (child), (gpointer *) &child);

  if (!g_test_quiet ())
    g_print ("Adding external child...\n");

  clutter_actor_set_name (child, "Child");
  clutter_actor_add_child (test, child);
  g_signal_connect (child, "parent-set", G_CALLBACK (on_parent_set),
                    &parent_set_called);
  g_signal_connect (child, "notify", G_CALLBACK (on_notify), &property_changed);
  g_signal_connect (child, "destroy", G_CALLBACK (on_destroy), &destroy_called);

  if (!g_test_quiet ())
    g_print ("Calling destroy()...\n");

  clutter_actor_destroy (test);
  g_assert_true (destroy_called);
  g_assert_false (parent_set_called);
  g_assert_false (property_changed);
  g_assert_null (child);
  g_assert_null (test);
}

static void
add_long_transition (ClutterActor *actor,
                     const char   *property,
                     float         to)
{
  g_autoptr (ClutterTransition) transition = NULL;

  transition = clutter_property_transition_new (property);
  clutter_transition_set_from (transition, G_TYPE_FLOAT, 0.0f);
  clutter_transition_set_to (transition, G_TYPE_FLOAT, to);
  clutter_transition_set_remove_on_complete (transition, TRUE);
  clutter_timeline_set_duration (CLUTTER_TIMELINE (transition), 100000);
  clutter_actor_add_transition (actor, property, transition);
}

static void
destroy_on_stopped (ClutterTransition *transition,
                    gboolean           is_finished,
                    ClutterActor      *actor)
{
  clutter_actor_destroy (actor);
}

/* Removing an actor stops the transitions of its subtree, and a stopped
 * transition's handler may destroy its actor (as an ease's done callback
 * completing a close effect does), which removes the actor's other
 * transitions and unparents it while Clutter is still going through them,
 * and through the actor's siblings. */
static void
actor_destruction_on_stopped_transition (void)
{
  ClutterActor *stage = clutter_test_get_stage ();
  g_autoptr (ClutterActor) group = g_object_ref_sink (clutter_actor_new ());
  ClutterActor *first = clutter_actor_new ();
  ClutterActor *second = clutter_actor_new ();
  const char *properties[] = { "x", "y", "width", "height" };

  clutter_actor_add_child (group, first);
  clutter_actor_add_child (group, second);
  clutter_actor_add_child (stage, group);
  clutter_actor_show (stage);
  g_object_add_weak_pointer (G_OBJECT (first), (gpointer *) &first);

  for (guint i = 0; i < G_N_ELEMENTS (properties); i++)
    {
      ClutterTransition *transition;

      add_long_transition (first, properties[i], 100.0f);
      transition = clutter_actor_get_transition (first, properties[i]);
      g_assert_true (clutter_timeline_is_playing (CLUTTER_TIMELINE (transition)));
      g_signal_connect_object (transition, "stopped",
                               G_CALLBACK (destroy_on_stopped), first, 0);
    }
  add_long_transition (second, "x", 100.0f);

  clutter_actor_remove_child (stage, group);

  g_assert_null (first);
  g_assert_null (clutter_actor_get_transition (second, "x"));

  clutter_actor_destroy (group);
}

static void
count_child_removed (ClutterActor *parent,
                     ClutterActor *child,
                     int          *count)
{
  (*count)++;
}

/* Removing an actor directly stops its transitions before it leaves its
 * parent, and a stopped handler that destroys the actor removes it from
 * that parent already: the removal must then end there, not remove the
 * child a second time (a second ::child-removed, the child count and the
 * parent's reference dropped twice). */
static void
actor_destruction_remove_child_on_stopped_transition (void)
{
  ClutterActor *stage = clutter_test_get_stage ();
  ClutterActor *parent = clutter_actor_new ();
  ClutterActor *child = clutter_actor_new ();
  ClutterTransition *transition;
  int child_removed = 0;

  clutter_actor_add_child (stage, parent);
  clutter_actor_add_child (parent, child);
  clutter_actor_show (stage);
  g_signal_connect (parent, "child-removed",
                    G_CALLBACK (count_child_removed), &child_removed);

  add_long_transition (child, "x", 100.0f);
  transition = clutter_actor_get_transition (child, "x");
  g_assert_true (clutter_timeline_is_playing (CLUTTER_TIMELINE (transition)));
  g_signal_connect_object (transition, "stopped",
                           G_CALLBACK (destroy_on_stopped), child, 0);

  /* held, so the old code's second unref shows as a count, not a crash */
  g_object_ref (child);
  clutter_actor_remove_child (parent, child);

  g_assert_cmpint (child_removed, ==, 1);
  g_assert_cmpint (clutter_actor_get_n_children (parent), ==, 0);
  g_assert_null (clutter_actor_get_parent (child));
  g_assert_cmpuint (G_OBJECT (child)->ref_count, ==, 1);
  g_object_unref (child);

  clutter_actor_destroy (parent);
}

CLUTTER_TEST_SUITE (
  CLUTTER_TEST_UNIT ("/actor/destruction", actor_destruction)
  CLUTTER_TEST_UNIT ("/actor/destruction/on-stopped-transition", actor_destruction_on_stopped_transition)
  CLUTTER_TEST_UNIT ("/actor/destruction/remove-child-on-stopped-transition", actor_destruction_remove_child_on_stopped_transition)
)
