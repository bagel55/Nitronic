# Audit P3, area A: asynchronous callbacks (shell/src, St excluded)

Scope covered: every *_async / g_dbus_proxy_call / g_dbus_connection_call /
g_dbus_proxy_new* / g_bus_get / GTask / GFile / GSubprocess / ibus / nm / mct /
gclue / polkit / gdm call site in shell/src outside st/ (about 240 call sites,
193 GAsyncReadyCallback bodies), traced to their callback and the owner's
dispose. Lists: calls2.txt, cbbodies.txt in this scratchpad.

Rule used: GTask-based results (GDBus, GDBusProxy, gdbus-codegen, ibus, libnm,
mct, gclue, polkit, GIO file/stream/subprocess) check the cancellable again at
propagate time (check_cancellable defaults TRUE), so "cancel in dispose, return
on CANCELLED before touching user_data" is sound even when the reply was
already queued. Nearly every ported callback follows that or holds a ref or
weak ref. That part is clean.

## Findings, ranked by harm

### 1. Overview startup GTask is dropped when another transition takes the single `pending` slot. Startup then never completes, and the desktop is left with no mouse input and no shortcuts.

- shell-overview.c:1149-1150 stores `startup_task` and sets `self->pending = PENDING_STARTUP`.
  The task is returned only in startup_done (443-458), which runs only from
  shell_overview_transition_done when `pending == PENDING_STARTUP` (481).
- Any transition during the ~1 s startup animation overwrites `pending`:
  animate_not_visible (521, `PENDING_HIDE_DONE`), on_gesture_end (688/692), animate_visible (504).
  During startup, `animation_in_progress` is FALSE and `visible` is TRUE, so
  shell_overview_hide -> animate_not_visible proceeds (509-521).
- Real callers during that window (action mode is NONE, which blocks keys and the
  hot corner, and the cover pane blocks clicks):
  - The session locks in the first second: shell_screen_shield_lock -> activate ->
    push "unlock-dialog" (shell-screen-shield.c:762-766). That mode has no overview,
    so session_updated (shell-overview.c:813) calls shell_overview_hide. Examples:
    `loginctl lock-session` / logind Lock from an autostart entry
    (autologin-then-lock setups), or a Lock over org.gnome.ScreenSaver.
  - org.gnome.Shell `OverviewActive=false` set over D-Bus
    (shell-shell-dbus.c:436), e.g. from a login script.
- Result: on_startup_animation_done (shell-main.c:800) never runs, so
  shell_layout_manager_overview_startup_done -> layout_manager_startup_complete
  (shell-layout-manager.c:1475) never runs. Consequences:
  - The full-screen, reactive, opacity-0 cover_pane (1427-1433) stays above
    windows and the panel, so the mouse is dead everywhere.
  - The window group keeps its primary-monitor clip.
  - The OSK box stays hidden.
  - Secondary-monitor backgrounds never show.
  - "startup-complete" never fires: action mode stays NONE (shell-main.c:965)
    until some modal pop, lock_if_was_locked is skipped, and so is the GDM
    RegisterSession call (shell-main.c:998).
  - Variant: if the startup eases finish after a hide has started, their
    transition_done consumes PENDING_HIDE_DONE early, so hide_done runs
    mid-animation and the overview vanishes abruptly.
- GNOME: runStartupAnimation awaits the controls' own promise, independent of
  hide(), and layoutManager always gets `.then(onComplete)`. Behaviour lost.
- Fix: give the startup its own completion path rather than the shared slot:
  - controls' startup_step_done calls a dedicated
    shell_overview_startup_animation_done(), not shell_overview_transition_done.
  - That function always returns `startup_task`, and changes state only if
    `shown_state == SHOWING`, as it does now.
  - Leave `pending` for show/hide only.
  - Alternatively, in animate_not_visible/animate_visible/on_gesture_end, when
    `pending == PENDING_STARTUP`, return the task first.

### 2. The notifications service leaks every reply it forwards (unbounded growth).

- dbus-services/nitronic-shell-notifications-service.c:177:
  `g_dbus_method_invocation_return_value (call->invocation, g_steal_pointer (&reply));`
- :250, same with a raw `GVariant *reply` that is never unref'd.
- return_value only consumes a *floating* variant. A reply from
  g_dbus_connection_call_finish is not floating: GDBus ref_sinks it, and the
  caller's ref is never dropped. The reply body (and the message's GBytes)
  therefore leaks on every Notify, CloseNotification, GetCapabilities and
  GetServerInformation, for the life of the session.
- The screensaver service does this right (screensaver-service/...:38-39 unrefs).
- Fix: keep the g_autoptr and pass `reply` without stealing it (177). At 240,
  declare `g_autoptr (GVariant) reply`.

## Checked and sound (no report)

- Ref or weak-ref holders: tray items, auth devices, background, automount,
  keyboard (OSK commit chain uses a GWeakRef), screenshot UI, VPN request,
  login dialog Find/Conflict data, location Authorizer, time limits.
- Cancel-in-dispose plus CANCELLED-first: mpris, bluetooth, modem, network
  indicator/portal, thunderbolt, date menu, calendar, status indicators,
  system dialogs, end-session (a singleton, never disposed), parental shield.
- GTask return-once: user verifier waiters, search update/provider tasks,
  login manager pending steps, IBus completion, sender checker, polkit/keyring
  (GNOME C).
- Several gaps are shared with GNOME (parity, not reported):
  - The app search waits forever if malcontent errors.
  - The inhibit-shortcuts lookup is not cancelled on hide.
  - The screenshot busy check runs before the sender check.
  - The VPN old-style exit/stdout race.
  - Wi-Fi scan polls until last-scan changes.

## Not covered

- st/ (out of scope).
- GNOME-native C read only at call/callback level: shell-screenshot.c,
  shell-app.c, shell-global.c, shell-network-agent.c,
  shell-polkit-authentication-agent.c, shell-keyring-prompt.c,
  hotplug-sniffer, calendar-server.
- The screencast service's recorder state machine, beyond ref balance.
- Signal-handler lifetimes not tied to an async call.
