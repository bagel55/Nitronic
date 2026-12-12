/*
 * Copyright (C) 2026 Nitronic contributors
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
 */

/*
 * An X11 client that frames its drawing the way GTK 3 does, with the
 * extended _NET_WM_SYNC_REQUEST counter: odd while a frame is drawn,
 * even when it's done, the next frame only after _NET_WM_FRAME_DRAWN.
 * Toolkits that draw through GL on top of this (the Unity editor) hit
 * the compositor's handling of these counters on every map and resize.
 *
 * Modes, picked by the first argument:
 *
 *   resize  Draws a green 100x100 frame, then on the test's signal
 *           (the _TEST_GO property) starts a frame, grows itself to
 *           300x300, fills it blue and ends the frame.
 *   paced   Draws frames back to back, each after the previous one's
 *           _NET_WM_FRAME_DRAWN, alternating colours, and publishes
 *           how many it drew in _TEST_FRAMES.
 */

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/sync.h>

#include <glib-unix.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x11-test-client-utils.h"

#define MWM_HINTS_DECORATIONS (1L << 1)

typedef struct
{
  unsigned long flags;
  unsigned long functions;
  unsigned long decorations;
  long input_mode;
  unsigned long status;
} MotifWmHints;

typedef struct
{
  Display *xdisplay;
  Window window;
  gboolean paced;
  gboolean popup;
  guint draw_id;

  XSyncCounter basic_counter;
  XSyncCounter extended_counter;
  int64_t serial;
  int64_t requested_serial;
  gboolean in_frame;
  gboolean waiting_frame_drawn;

  unsigned long green;
  unsigned long blue;
  int width;
  int height;
  gboolean grown;
  long frames;

  Atom atom_test_go;
  Atom atom_test_frames;
  Atom atom_frame_drawn;
  Atom atom_sync_request;
  Atom atom_wm_protocols;
} Client;

static void
set_counter (Client  *client,
             int64_t  value)
{
  XSyncValue sync_value;

  XSyncIntsToValue (&sync_value,
                    value & G_GUINT64_CONSTANT (0xffffffff),
                    value >> 32);
  XSyncSetCounter (client->xdisplay, client->extended_counter, sync_value);
  client->serial = value;
}

static void
begin_frame (Client *client)
{
  /* Odd: the compositor holds the window's content */
  set_counter (client, client->serial % 2 ? client->serial : client->serial + 1);
  client->in_frame = TRUE;
}

static void
end_frame (Client *client)
{
  int64_t value = client->serial + 1;

  /* Even, and at least the serial a sync request asked for */
  if (client->requested_serial > value)
    value = client->requested_serial + (client->requested_serial % 2);

  set_counter (client, value);
  client->in_frame = FALSE;
  client->waiting_frame_drawn = TRUE;
  XFlush (client->xdisplay);
}

static void
fill (Client        *client,
      unsigned long  pixel)
{
  GC gc = XCreateGC (client->xdisplay, client->window, 0, NULL);

  XSetForeground (client->xdisplay, gc, pixel);
  XFillRectangle (client->xdisplay, client->window, gc,
                  0, 0, client->width, client->height);
  XFreeGC (client->xdisplay, gc);
}

static void
draw_frame (Client *client)
{
  begin_frame (client);
  fill (client, client->frames % 2 ? client->blue : client->green);
  client->frames++;
  end_frame (client);

  if (client->paced)
    {
      XChangeProperty (client->xdisplay, client->window,
                       client->atom_test_frames, XA_CARDINAL, 32,
                       PropModeReplace, (unsigned char *) &client->frames, 1);
      XFlush (client->xdisplay);
    }
}

/* As GTK: a new size is laid out at once, with the counter even, and
 * painted on the next tick of its frame clock */
static gboolean
draw_resized (gpointer user_data)
{
  Client *client = user_data;

  client->draw_id = 0;
  if (client->popup)
    {
      fill (client, client->blue);
      XFlush (client->xdisplay);
    }
  else
    {
      begin_frame (client);
      fill (client, client->frames++ % 2 ? client->blue : client->green);
      end_frame (client);
    }

  return G_SOURCE_REMOVE;
}

static gboolean
on_xevent (XEvent   *xevent,
           gpointer  user_data)
{
  Client *client = user_data;

  switch (xevent->type)
    {
    case ConfigureNotify:
      if (xevent->xconfigure.width == client->width &&
          xevent->xconfigure.height == client->height)
        break;

      client->width = xevent->xconfigure.width;
      client->height = xevent->xconfigure.height;

      /* The grown frame: drawn while the counter is odd, then ended */
      if (client->in_frame && client->width == 300)
        {
          fill (client, client->blue);
          end_frame (client);
        }
      else if (!client->in_frame && !client->draw_id)
        {
          client->draw_id = g_timeout_add (16, draw_resized, client);
        }
      break;

    case PropertyNotify:
      if (!client->paced && !client->grown &&
          xevent->xproperty.atom == client->atom_test_go)
        {
          client->grown = TRUE;
          if (!client->popup)
            begin_frame (client);
          XResizeWindow (client->xdisplay, client->window, 300, 300);
          XFlush (client->xdisplay);
        }
      break;

    case ClientMessage:
      if (xevent->xclient.message_type != client->atom_wm_protocols)
        {
          if (xevent->xclient.message_type == client->atom_frame_drawn)
            {
              client->waiting_frame_drawn = FALSE;
              if (client->paced)
                draw_frame (client);
            }
          break;
        }

      if ((Atom) xevent->xclient.data.l[0] == client->atom_sync_request)
        {
          client->requested_serial =
            ((int64_t) xevent->xclient.data.l[3] << 32) |
            (xevent->xclient.data.l[2] & G_GUINT64_CONSTANT (0xffffffff));
        }
      break;

    case Expose:
      if (client->popup || !client->in_frame)
        fill (client, client->grown ? client->blue : client->green);
      break;

    default:
      break;
    }

  return G_SOURCE_CONTINUE;
}

static gboolean
on_sigterm (gpointer user_data)
{
  g_main_loop_quit (user_data);

  return G_SOURCE_REMOVE;
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (GMainLoop) loop = g_main_loop_new (NULL, FALSE);
  Client client = { 0 };
  XSetWindowAttributes attrs;
  XSyncValue zero;
  MotifWmHints hints = { 0 };
  Atom protocols[2];
  Atom counters_atom, motif_atom;
  XSyncCounter counters[2];
  Colormap cmap;
  XColor color, dummy;
  int screen, event_base, error_base;
  GSource *source;

  client.paced = argc > 1 && g_str_equal (argv[1], "paced");
  client.popup = argc > 1 && g_str_equal (argv[1], "popup");

  client.xdisplay = XOpenDisplay (NULL);
  if (!client.xdisplay)
    {
      fprintf (stderr, "Failed to open display\n");
      return EXIT_FAILURE;
    }

  if (!XSyncQueryExtension (client.xdisplay, &event_base, &error_base) ||
      !XSyncInitialize (client.xdisplay, &event_base, &error_base))
    {
      fprintf (stderr, "No XSync\n");
      return EXIT_FAILURE;
    }

  g_unix_signal_add (SIGTERM, on_sigterm, loop);

  screen = DefaultScreen (client.xdisplay);
  cmap = DefaultColormap (client.xdisplay, screen);
  XAllocNamedColor (client.xdisplay, cmap, "green", &color, &dummy);
  client.green = color.pixel;
  XAllocNamedColor (client.xdisplay, cmap, "blue", &color, &dummy);
  client.blue = color.pixel;

  client.atom_test_go = XInternAtom (client.xdisplay, "_TEST_GO", False);
  client.atom_test_frames = XInternAtom (client.xdisplay, "_TEST_FRAMES", False);
  client.atom_frame_drawn = XInternAtom (client.xdisplay, "_NET_WM_FRAME_DRAWN", False);
  client.atom_sync_request = XInternAtom (client.xdisplay, "_NET_WM_SYNC_REQUEST", False);
  client.atom_wm_protocols = XInternAtom (client.xdisplay, "WM_PROTOCOLS", False);
  counters_atom = XInternAtom (client.xdisplay, "_NET_WM_SYNC_REQUEST_COUNTER", False);
  motif_atom = XInternAtom (client.xdisplay, "_MOTIF_WM_HINTS", False);

  client.width = 100;
  client.height = 100;
  attrs.background_pixmap = None;
  attrs.event_mask = StructureNotifyMask | ExposureMask | PropertyChangeMask;
  attrs.override_redirect = client.popup;
  client.window = XCreateWindow (client.xdisplay, RootWindow (client.xdisplay, screen),
                                 100, 100, client.width, client.height, 0,
                                 CopyFromParent, InputOutput, CopyFromParent,
                                 CWBackPixmap | CWEventMask | CWOverrideRedirect,
                                 &attrs);
  set_x11_window_title (client.xdisplay, client.window,
                        client.paced ? "xwayland-sync-frames-paced" :
                        client.popup ? "xwayland-sync-frames-popup" :
                                       "xwayland-sync-frames-resize");

  if (client.popup)
    {
      /* A menu or tooltip: no window manager protocols, drawn at once */
      XMapWindow (client.xdisplay, client.window);
      XSync (client.xdisplay, False);
      source = x11_event_source_new (client.xdisplay, on_xevent, &client);
      fill (&client, client.green);
      XFlush (client.xdisplay);
      g_main_loop_run (loop);
      g_source_destroy (source);
      g_source_unref (source);
      XCloseDisplay (client.xdisplay);
      return EXIT_SUCCESS;
    }

  hints.flags = MWM_HINTS_DECORATIONS;
  XChangeProperty (client.xdisplay, client.window, motif_atom, motif_atom, 32,
                   PropModeReplace, (unsigned char *) &hints,
                   sizeof (hints) / sizeof (unsigned long));

  protocols[0] = XInternAtom (client.xdisplay, "WM_DELETE_WINDOW", False);
  protocols[1] = client.atom_sync_request;
  XSetWMProtocols (client.xdisplay, client.window, protocols, 2);

  XSyncIntToValue (&zero, 0);
  client.basic_counter = XSyncCreateCounter (client.xdisplay, zero);
  client.extended_counter = XSyncCreateCounter (client.xdisplay, zero);
  counters[0] = client.basic_counter;
  counters[1] = client.extended_counter;
  XChangeProperty (client.xdisplay, client.window, counters_atom, XA_CARDINAL, 32,
                   PropModeReplace, (unsigned char *) counters, 2);

  /* As GTK: frozen from the start, until the first frame is drawn */
  begin_frame (&client);
  XMapWindow (client.xdisplay, client.window);
  XSync (client.xdisplay, False);

  source = x11_event_source_new (client.xdisplay, on_xevent, &client);
  draw_frame (&client);

  g_main_loop_run (loop);

  g_source_destroy (source);
  g_source_unref (source);
  XDestroyWindow (client.xdisplay, client.window);
  XCloseDisplay (client.xdisplay);

  return EXIT_SUCCESS;
}
