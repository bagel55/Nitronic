/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests the overview's window layout on sizes that once gave NaN slots: a
 * window with no size yet, and an area smaller than its spacing (the
 * overview's own transitions pass through both). */
#include "config.h"

#include <math.h>

#include "shell-window-layout-strategy.h"

static void
check_slots (const ShellLayoutWindow *windows,
             guint                    n_windows,
             const graphene_rect_t   *area)
{
  g_autoptr (ShellWindowLayout) layout =
    shell_window_layout_new_best (windows, n_windows, 720, 24, 24, area);
  g_autoptr (GArray) slots = shell_window_layout_get_slots (layout, area);

  g_assert_cmpuint (slots->len, ==, n_windows);
  for (guint i = 0; i < slots->len; i++)
    {
      ShellLayoutSlot *slot = &g_array_index (slots, ShellLayoutSlot, i);

      g_assert_true (isfinite (slot->x) && isfinite (slot->y));
      g_assert_true (isfinite (slot->width) && isfinite (slot->height));
      g_assert_cmpfloat (slot->width, >=, 0);
      g_assert_cmpfloat (slot->height, >=, 0);
    }
}

static void
test_zero_sized_window (void)
{
  ShellLayoutWindow windows[] = {
    { GRAPHENE_RECT_INIT (100, 100, 640, 480), NULL },
    { GRAPHENE_RECT_INIT (0, 0, 0, 0), NULL },
    { GRAPHENE_RECT_INIT (200, 50, 800, 600), NULL },
  };
  graphene_rect_t area = GRAPHENE_RECT_INIT (0, 32, 1280, 688);

  check_slots (windows, 1, &windows[1].bounding_box);
  check_slots (&windows[1], 1, &area);
  check_slots (windows, G_N_ELEMENTS (windows), &area);
}

static void
test_tiny_area (void)
{
  ShellLayoutWindow windows[] = {
    { GRAPHENE_RECT_INIT (100, 100, 640, 480), NULL },
    { GRAPHENE_RECT_INIT (0, 0, 0, 0), NULL },
    { GRAPHENE_RECT_INIT (200, 50, 800, 600), NULL },
    { GRAPHENE_RECT_INIT (10, 10, 300, 200), NULL },
  };
  graphene_rect_t tiny = GRAPHENE_RECT_INIT (0, 0, 10, 10);
  graphene_rect_t empty = GRAPHENE_RECT_INIT (0, 0, 0, 0);

  check_slots (windows, G_N_ELEMENTS (windows), &tiny);
  check_slots (windows, G_N_ELEMENTS (windows), &empty);
}

int
main (int    argc,
      char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/window-layout/zero-sized-window", test_zero_sized_window);
  g_test_add_func ("/window-layout/tiny-area", test_tiny_area);

  return g_test_run ();
}
