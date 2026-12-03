# Audit P2D: screenshot service, global, D-Bus services, break/time limits, session, auth

Read-only audit. Ranked by harm.

## 1. Use-after-free: flash callback fires on a freed Request when the PNG write fails
- C: shell/src/shell-screenshot-ui.c:4667-4673 (on_screenshot_taken -> flashspot_fire (area, on_request_flashed, request)),
  :4676-4701 (on_shot_done: a failed shot sets request->flash = FALSE, then request_maybe_complete frees the Request),
  :4414-4424 (on_flash_done calls data->done (data->user_data) unconditionally), :4658-4664 (on_request_flashed writes request->flash_done).
- Why: upstream shell/src/shell-screenshot.c emits SCREENSHOT_TAKEN right after the grab and before the PNG write thread
  finishes (:735 for screenshot, :661 for window, same for area). So the flash is already running when the write fails.
  on_shot_done then sees shot_ok=FALSE, clears request->flash, completes and frees the Request; ~flash duration later
  on_flash_done calls on_request_flashed (freed request) -> writes freed memory and calls request_maybe_complete on it,
  which can return on a freed invocation and free it again.
- JS: screenshot.js:3010-3085 (ScreenshotService) used Promise.all over the flash and the shot; a rejected shot just
  returned (false, '') and the flash had nothing to touch.
- Trigger: portal screenshot dialog (portal/src/screenshotdialog.c:248-264, 295, 319) or media-keys Screenshot with
  flash=TRUE while the target can't be written (full disk, read-only Pictures dir after g_file_create succeeded, I/O error).
- Owner sees: shell crash (session dies) after a failed screenshot instead of an error toast.
- Fix: keep the FlashData pointer in Request and null its done/user_data in request_free; or, on failure, don't clear
  request->flash if the flash already started (track flash_started) so completion waits for the flash.

## 2. NULL dereference: ScreenshotWindow with no focused window
- C: shell/src/shell-screenshot.c:976-986 reports G_IO_ERROR_PENDING via g_task_report_new_error with user_data NULL
  (also for "no focus window"); shell/src/shell-screenshot-ui.c:4676-4683 on_shot_done reads request->kind -> NULL deref.
  Same NULL user_data in the area busy path shell-screenshot.c:879-883 (reachable only if two shots overlap on one shooter;
  each Request has its own shooter, so lower risk).
- JS: screenshot.js:3041-3062 ScreenshotWindowAsync caught the error and returned (false, ''). GJS closures made the NULL
  user_data harmless; a C caller dies.
- Trigger: portal screenshot dialog "Window" mode with a delay, focus lands on the desktop/shell (empty workspace,
  overview) when the timer fires; or org.gnome.Shell.Screenshot.ScreenshotWindow from media keys with nothing focused.
- Owner sees: shell crash.
- Fix: pass user_data in both g_task_report_new_error calls (upstream bug, but the C caller is ours); a separate
  "no window" error code would be clearer.

## 3. Low: time-limits finish functions misclassify real D-Bus results
- C: shell/src/shell-time-limits-system.c:273-285 and :311-321 test `G_IS_TASK (result)` to detect the locally reported
  error, but GDBusConnection results are GTasks too. Works now only because the reported task path and the real path
  happen to be handled compatibly; a remote error isn't stripped and propagate_boolean is used on a pointer-result task.
- Fix: g_async_result_is_tagged (result, <the report source tag>) instead of G_IS_TASK.

## 4. Low (upstream code): PickColor leaks per pointer motion
- C: shell/src/shell-screenshot.c:1037-1063 pick_color / do_grab_screenshot :363-365 replace screenshot->image and
  ->datetime without freeing the previous ones; each pointer move during PickColor leaks a 1x1 surface and a GDateTime.
  Finish asserts on NULL image if the paint fails.
- Fix: g_clear_pointer before reassigning.

## Checked, no fault found
- shell-shell-dbus.c vs shellDBus.js (f68a077): methods, sender checks, signals match.
- shell-introspect.c vs introspect.js: dirty flags, eligibility, sender checker match.
- shell-break-manager.c, shell-break-dispatcher.c, shell-screen-time-clock.c vs breakManager.js: match (C stricter in places).
- shell-time-limits-manager.c update_state :326-418 vs JS 928-1021: match.
- shell-session-mode.c, shell-component-manager.c, shell-system-actions.c, shell-parental-controls.c: match JS.
- shell-main.c on_session_updated :644-692 vs main.js _sessionUpdated: match.
- shell-global.c push/pop modal :1867-2021: matches GNOME's grab stack.
- shell-screenshot-ui.c UI (open/close/finish_closing, stage capture, save, screencast start/stop, proxy ready,
  keybindings, pickers 3895-4400): no lifetime fault found.
- shell-auth-widgets.c AuthList, QR code (cancellable held), ConflictingSessionDialog (pop_modal on force-stop matches JS).
- shell-auth-devices.c: realm/fingerprint/smartcard async callbacks hold refs or cancellables; singletons for credentials/FIDO2.

## Not reached / partial
- shell-screenshot-ui.c AreaSelector (~650-1570) skimmed only.
- shell-auth-widgets.c ~635-1600 (web login dialog, auth menu button) not read.
- shell-time-limits-dispatcher.c outlined only.
- shell-global.c outside the modal stack (upstream code) not reviewed.
- shell-main.c initialize_ui / startup partly read.
