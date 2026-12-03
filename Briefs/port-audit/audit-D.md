# Audit D: lock, login, session and core (read-only)

JS sources compared were extracted from 47a7354^ (shell/js/gdm/*.js, ui/unlockDialog.js,
ui/screenShield.js, ui/userWidget.js). Ranked by harm.

## 1. Login asks for a username under the user it already shows (the owner's report). REGRESSION, every greeter login
- C: shell-user-verifier.c:3320-3327 (on_user_verifier). When GDM refuses the reauthentication
  channel with AccessDenied (it does that for every user who has no running session), the C code
  runs `g_clear_pointer (&data->user_name, g_free); get_proxies (data);`. Then begin_next_service
  (3276) gives the services NULL, so auth_services_begin_verification ends up calling
  BeginVerification with no user (764-770).
- JS: gdm/userVerifier.js:89-101 and 321-337. `_getUserVerifierProxies(null, ...)` only picks the
  channel. `begin()` still calls `s.beginVerification(userName, proxies)` with the original name,
  so GNOME calls BeginVerificationForUser.
- How it happens: greeter → click a user → begin_verification_for_item (login-dialog 2194) →
  open_reauthentication_channel fails with AccessDenied → fallback with no user → PAM's own
  "Username:" prompt reaches legacy_on_info_query → the prompt shows "Username" under the
  avatar, then "Password". The same path follows a wrong password.
- What else the NULL name breaks:
  - auth_services_can_retry (447) is always false at the greeter. One wrong password sends the
    user back to the user list; GNOME allows 3 tries in place.
  - legacy_can_start_service (1457) never starts gdm-fingerprint at login.
  - "Not listed?" asks for the username twice (on_username_entered → begin(answer) → the same
    fallback).
- Fix: keep data->user_name for the services. Add a separate `gboolean reauth` (or
  `char *channel_user`) to BeginData; only get_proxies and on_user_verifier read it, and only
  that is cleared on fallback. Test module: the greeter with a fake GDM that answers
  OpenReauthenticationChannel with AccessDenied; assert BeginVerificationForUser is called.

## 2. Segfault: ConflictData is used after it is freed (Session Already Running dialog)
- C: shell-login-dialog.c:1717-1726 (on_conflict_timeout), 1728-1738
  (on_conflict_session_removed) and 1740-1746 (on_conflict_cancel). Each calls
  shell_modal_dialog_close() and then dereferences `data`.
- Why it can be freed: close() emits "closed" synchronously whenever the fade has zero duration.
  That happens in shell-modal-dialog.c:375-379 → shell-ease.c:232/247, when the actor is unmapped
  or animations are inhibited. shell-main.c:464 inhibits them on a greeter without GPU
  acceleration (llvmpipe/VM) and during remote sessions. on_conflict_closed (1757) then runs
  conflict_data_free. `data->self` sits at offset 0, which malloc's tcache pointer overwrites, so
  the next `data->self->auth_prompt` or `finish_and_start_session (data->self, data->service)`
  jumps through garbage → SIGSEGV.
- JS: gdm/loginDialog.js:1150-1180. The closures captured `this`, not a freed struct.
- Trigger: log in as a user whose session is still active, on such a greeter. Then press Cancel,
  wait out the 60 s timeout, or let the old session end.
- Fix: in each handler take what's needed (a ref on self, a copy of service) before close(), or
  free ConflictData from an idle.

## 3. Unlock dialog destroys its auth prompt from inside the prompt's own reset(). UAF, segfault in the FAILED case
- C: shell-auth-prompt.c:1122-1150. reset() emits "failed"/"cancelled" and then keeps using
  `self`: it reads self->mode, and on FAILED it calls `g_signal_emit (self, RESET)`. The
  unlock dialog's handler on_fail (shell-unlock-dialog.c:1031) → show_clock → ease_adjustment
  (1240-1245) takes the instant branch when animations are inhibited or the dialog is unmapped →
  maybe_destroy_auth_prompt → clutter_actor_destroy. The parent held the only ref, so the prompt
  is freed mid-reset. Its dispose also destroys the ShellUserVerifier, which may itself be
  mid-emission (on_verifier_reset).
- Triggers with no event to hold a ref:
  - the screen fades while the prompt is up: screen-shield 407-408 → dialog_cancel;
  - the 2-minute idle watch on_escape (unlock 1352);
  - prepare-for-sleep (shield 968).
  With CANCELLED this is a use-after-free read. With FAILED (a cancel during
  VERIFICATION_IN_PROGRESS after allowed-failures) it emits on a freed instance → SIGSEGV.
- JS: ui/unlockDialog.js had the same flow, but GC kept the object alive.
- Fix: hold a ref across shell_auth_prompt_reset(); after the failed/cancelled emission, return
  if dispose ran (self->verifier == NULL). Or defer maybe_destroy_auth_prompt to an idle.

## 4. Possible NULL deref: user_list_contains with a NULL name (C-only; library side unconfirmed)
- C: shell-login-dialog.c:449-453 calls g_hash_table_contains(items, act_user_get_user_name(user))
  with g_str_hash, so a NULL name crashes.
- Caller: on_user_changed (1197) on ActUserManager "user-changed". user_list_remove_user and
  user_list_add_user guard NULL; this one doesn't.
- JS: containsUser indexed `_items[null]`, which is harmless.
- Likely trigger: accounts-daemon restarting while the greeter is up, so the user proxy loses its
  cached properties. I could not check libaccountsservice's emission here.
- Fix: return FALSE when the name is NULL.

## 5. Use-after-free read in on_service_started
- C: shell-user-verifier.c:710 reads `data->self->user_name` before it looks at the error.
- How self can be gone: AuthServices is freed by update_auth_services (a login-screen gsetting
  changes) or by shell_user_verifier_destroy (the unlock dialog destroying the prompt while a
  begin is in flight). The cancelled callback still lands and reads the freed struct. It doesn't
  crash today because both _finish functions behave the same, but ASan will flag it.
- Fix: record `for_user` in StartData; handle CANCELLED before touching data->self.

## 6. -1 "unknown" disable_user_list is treated as TRUE
- C: shell-login-dialog.c:1510 (`!self->disable_user_list`), 1994, 2009, 2029, 2061.
- JS: `_disableUserList = undefined`, which is falsy (loginDialog.js:503, 977).
- Trigger: any auth-prompt reset before startup-complete (idle or suspend → dialog_cancel) shows
  the username entry instead of the user list.
- Fix: `== TRUE`.

## 7. Done callbacks ignore `finished` where JS used onComplete
- C: shell-login-dialog.c:1612 on_session_start_faded calls StartSessionWhenReady even if the
  fade was replaced. 1546 on_activation_faded_in drops the bindings start_session just made, so
  the panel doesn't fade with the dialog.
- Low: needs a VT switch back to the greeter within 250 ms of a login.

## 8. Leaks
- 8a. shell-login-dialog.c:1530-1535: the array holds an extra ref on each GBinding, but its free
  func is g_binding_unbind, which only drops the binding's own ref. So every bind_opacity leaks
  one GBinding per ui_group child. Fix: free func = unbind + unref.
- 8b. start_timed_login (2120-2127): restarting the countdown (any key or click) removes the
  idle source whose hold was never released. The old batch's on_task_released ref and that hold
  leak each time (timed login only).
- 8c. ShellUserVerifier: GTask waiters ref the verifier as their source object. A verifier
  disposed with queued messages keeps itself alive through message_waiters.

## 9. Dangling timed_login_item
- C: shell-login-dialog.c:2016 stores a raw item pointer. user_list_remove_user (417) can destroy
  that item (the user is removed or locked during the ≥5 s idle wait). Then timed_task_focus_item
  and timed_task_countdown dereference freed memory.
- Fix: a weak pointer.

## 10. FinishData outlives the prompt
- C: shell-auth-prompt.c:1236-1255. `disconnect_by_data(verifier, self)` in dispose (1559)
  doesn't remove FinishData's handler, so shell_user_verifier_destroy → clear_message_queue
  fires no-more-messages → done() (screen-shield continue_deactivate) runs from inside the
  prompt's dispose.
- Fix: track FinishData in the prompt and disconnect it in dispose.

## Not reached, or only skimmed
- Not reached: shell-global.c, shell-shell-dbus.c, shell-introspect.c, shell-screenshot.c,
  shell-screenshot-ui.c (grep only; singleton), shell-break-*.c, shell-time-limits-*.c,
  shell-screen-time-clock.c, shell-component-manager.c, shell-system-actions.c,
  shell-parental-controls.c, shell-session-mode.c.
- Partly read: shell-main.c (startup and animations only), shell-auth-widgets.c (menu button
  and conflict dialog only), shell-auth-devices.c (realm manager only).

## On the greeter segfault
I found no definite crash with animations on. If the owner's greeter runs without GPU
acceleration (St inhibits animations then), #2 and #3 become live. #4 is the only candidate that
needs neither. The greeter's core dump (coredumpctl, user gdm) would settle it.
