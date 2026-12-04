# A NixOS virtual machine with only Nitronic: the real greeter, the real session.
# Drives what the headless boot check can't: signing in through the greeter, the
# lock screen, and USB hotplug (before locking, since the shell automounts only
# in an unlocked session). A tool for sessions, not a CI check (the testing
# skill → The VM session test). Every step takes a screenshot; findings are
# collected and the test fails at the end with all of them, after dumping both
# shells' journals and any coredump.
{ nitronicModule }:
{ pkgs, lib, ... }:
let
  password = "foobar";

  # A small FAT stick with one file on it, plugged in through QEMU's monitor.
  usbImage = pkgs.runCommand "nitronic-test-usb.img" {
    nativeBuildInputs = [ pkgs.dosfstools pkgs.mtools ];
  } ''
    mkfs.vfat -n TESTSTICK -C $out 16384
    echo hello > hello.txt
    mcopy -i $out hello.txt ::/hello.txt
  '';
in
{
  name = "nitronic-vm-session";

  enableOCR = true;
  # The module adds Nitronic's overlay through nixpkgs.overlays.
  node.pkgsReadOnly = false;

  nodes.machine = { ... }: {
    imports = [ nitronicModule ];

    users.users.alice = {
      isNormalUser = true;
      description = "Alice Foobar";
      inherit password;
      uid = 1000;
    };

    services.desktopManager.nitronic.enable = true;
    services.displayManager.nitronic-greeter.debug = true;

    # Indexers only eat the emulated CPU here.
    services.gnome.localsearch.enable = false;

    virtualisation = {
      memorySize = 4096;
      cores = 4;
      resolution = { x = 1280; y = 800; };
      # USB controller for the hotplug step.
      qemu.options = [ "-device qemu-xhci,id=xhci" ];
    };
    environment.systemPackages = [ pkgs.usbutils ];
  };

  testScript = ''
    import os, shutil, re

    findings = []
    def finding(msg):
        print("FINDING: " + msg)
        findings.append(msg)

    # The greeter runs as GDM's dynamic users (gdm-greeter, gdm-greeter-2, ...).
    USERS = {"greeter": "^gdm", "alice": "^alice$"}

    def shell_cmd(who):
        # The shell by its process name (wrapped or not); the portal helper's is longer.
        # (pgrep refuses patterns longer than 15 characters.)
        return (f"ps -eo pid=,user:32=,comm= | awk '$2 ~ /{USERS[who]}/ && $3 ~ /^[.]?nitronic-shell$/ "
                "{print $1; f=1; exit} END {exit !f}'")

    def shell_pid(who):
        out = machine.execute(shell_cmd(who))[1].strip()
        return out or None

    shell_uids = {"alice": "1000"}

    def coredumps():
        status, out = machine.execute("coredumpctl list --no-pager --no-legend 2>/dev/null")
        return out.strip()

    def screen_text():
        try:
            return machine.get_screen_text()
        except Exception as e:
            print(f"OCR failed: {e}")
            return ""

    def dump():
        print("==== loginctl")
        print(machine.execute("loginctl list-sessions --no-pager; loginctl list-users --no-pager")[1])
        for who, uid in shell_uids.items():
            print(f"==== journal of the {who} (uid {uid})")
            print(machine.execute(f"journalctl -b --no-pager -o short-monotonic _UID={uid} | tail -n 400")[1])
        print("==== greeter (display-manager.service)")
        print(machine.execute("journalctl -b --no-pager -o short-monotonic -u display-manager.service | tail -n 300")[1])
        print("==== PAM / auth")
        print(machine.execute("journalctl -b --no-pager -o short-monotonic | grep -iE 'pam|gdm-password|auth' | tail -n 100")[1])
        print("==== coredumps")
        print(machine.execute("coredumpctl info --no-pager 2>&1 | head -n 400")[1])

    def conversations():
        # GDM logs this when a PAM conversation is up, both for the greeter
        # and for a reauthentication (unlock) session.
        out = machine.execute("journalctl -b --no-pager | grep -c 'Emitting conversation-started signal'")[1]
        return int(out.strip() or 0)

    def wait_conversation(before, what, keep_awake=False):
        # Under emulation GDM can take half a minute to answer; typing earlier
        # loses the keys, so wait until the conversation is up. The unlock
        # dialog goes back to the clock after 2 minutes without input, as
        # GNOME's does, and a loaded emulated guest once took longer than that
        # to open the conversation: keep_awake presses Shift, which does
        # nothing else there, every 30 s, as a waiting user's touch would.
        waited = 0
        while waited < 300:
            if conversations() > before:
                return True
            if keep_awake and waited % 30 == 0 and waited > 0:
                machine.send_key("shift")
            machine.sleep(5)
            waited += 5
        finding(f"no PAM conversation started after {what}")
        return False

    def reauth_opens():
        # GDM's daemon logs this once per OpenReauthenticationChannel call.
        out = machine.execute("journalctl -b --no-pager | grep -c 'trying to open reauthentication channel'")[1]
        return int(out.strip() or 0)

    def finish():
        # A crash anywhere in the session is a finding, not only around USB.
        if coredumps() and not any("coredump" in f for f in findings):
            finding("coredump during the run:\n" + coredumps())
        dump()
        if findings:
            raise Exception("findings:\n" + "\n".join(findings))

    machine.start()

    with subtest("greeter comes up"):
        machine.wait_for_unit("display-manager.service", timeout=1800)
        machine.wait_until_succeeds(shell_cmd("greeter"), timeout=1800)
        # The greeter lists users once AccountsService's user manager reports
        # it has loaded (GNOME waits the same way); under emulation that takes
        # from about 40 s to several minutes after the shell starts. Pressing
        # Return before the list fills selects nothing, so wait for the user,
        # and record a list that never fills as a finding.
        try:
            machine.wait_for_text("Alice", timeout=900)
        except Exception:
            finding("the greeter's user list stayed empty (01-greeter.png)")
        machine.sleep(5)
        machine.screenshot("01-greeter")
        greeter_pid = shell_pid("greeter")
        print(f"greeter shell pid {greeter_pid}")
        shell_uids["greeter"] = machine.succeed(f"stat -c %u /proc/{greeter_pid}").strip()
        print(machine.execute("ps -eo user,pid,comm,args | grep -i [n]itronic")[1])
        text = screen_text()
        print(f"OCR greeter: {text!r}")

    with subtest("select the user, expect a password prompt"):
        before = conversations()
        machine.send_key("ret")
        wait_conversation(before, "selecting the user")
        machine.sleep(10)
        machine.screenshot("02-after-select-user")
        text = screen_text()
        print(f"OCR after select: {text!r}")
        if re.search(r"(?i)user ?name", text):
            finding("greeter asked for a username after the user was selected (02-after-select-user.png)")
        elif not re.search(r"(?i)pass", text):
            print("OCR saw neither prompt; see the screenshot and the PAM journal")
        if machine.execute("journalctl -b --no-pager | grep -qE 'queuing setup for user: alice|Set up service gdm-password for username alice'")[0] != 0:
            finding("the greeter started PAM without the selected user (journal has no setup for user alice)")
        if shell_pid("greeter") != greeter_pid:
            finding(f"greeter shell changed pid after selecting the user (was {greeter_pid})")
            if coredumps():
                finding("coredump after selecting the user:\n" + coredumps())
        machine.send_chars("${password}\n")

    with subtest("user session starts"):
        try:
            machine.wait_until_succeeds(shell_cmd("alice"), timeout=900)
        except Exception:
            # Maybe the prompt really was a username prompt: answer it and try once more.
            machine.screenshot("03-no-session")
            finding("no user shell after typing the password (03-no-session.png)")
            machine.send_chars("alice\n")
            machine.sleep(20)
            machine.send_chars("${password}\n")
            try:
                machine.wait_until_succeeds(shell_cmd("alice"), timeout=900)
                finding("sign-in only worked after typing the username again")
            except Exception:
                machine.screenshot("03-no-session-retry")
                finish()
                raise
        machine.sleep(90)
        machine.screenshot("03-session")
        session_pid = shell_pid("alice")
        session_id = machine.succeed("loginctl list-sessions --no-legend | awk '$3==\"alice\"{print $1}' | head -n1").strip()
        print(f"user shell pid {session_pid}, session {session_id}")
        print(machine.succeed(f"loginctl show-session {session_id} -p Type -p State -p Active"))

    with subtest("Nix profile folders GLib watches"):
        # nixpkgs' GLib watches these for apps and polls a missing one every 4 s
        # (nix/nixos/default.nix makes them)
        for d in ["/etc/profiles/per-user", "/nix/var/nix/profiles/per-user/alice",
                  "/home/alice/.local/state/nix/profiles"]:
            if machine.execute(f"test -d {d}")[0] != 0:
                finding(f"{d} is missing in the user session: GLib polls it every 4 s")

    with subtest("window-manager defaults"):
        # GNOME's defaults (the shell's schema override) read in the user shell's own
        # environment: its desktop names, schema dirs, overrides and settings backend.
        env = machine.succeed(f"tr '\\0' '\\n' < /proc/{session_pid}/environ | grep -E '^(XDG_|DESKTOP_SESSION|NIX_GSETTINGS|GIO_|GSETTINGS|DBUS_SESSION|HOME=)'")
        print(env)
        envargs = " ".join("'" + l + "'" for l in env.split("\n") if l)
        for key in ["dynamic-workspaces", "edge-tiling", "attach-modal-dialogs",
                    "workspaces-only-on-primary", "focus-change-on-pointer-rest"]:
            value = machine.succeed(f"runuser -u alice -- env {envargs} ${pkgs.glib.bin}/bin/gsettings get io.github.bagel55.Nitronic.Compositor {key}").strip()
            print(f"{key} = {value}")
            if value != "true":
                finding(f"compositor {key} is {value} in the user session; GNOME's default is true")

    with subtest("USB hotplug"):
        img = os.path.join(os.environ.get("TMPDIR", "/tmp"), "nitronic-usb.img")
        shutil.copyfile("${usbImage}", img)
        os.chmod(img, 0o644)
        before = coredumps()
        print(machine.send_monitor_command(f"drive_add 0 if=none,id=usb1,file={img},format=raw"))
        print(machine.send_monitor_command("device_add usb-storage,bus=xhci.0,drive=usb1,id=usbstick"))
        machine.sleep(60)
        machine.screenshot("04-usb-plugged")
        print(machine.execute("lsusb; lsblk; findmnt -t vfat; ls /run/media/alice 2>&1")[1])
        if shell_pid("alice") != session_pid:
            finding(f"user shell gone or restarted after plugging a USB stick (was {session_pid}, now {shell_pid('alice')}; 04-usb-plugged.png)")
        if coredumps() != before:
            finding("coredump after plugging a USB stick:\n" + coredumps())
        print(machine.send_monitor_command("device_del usbstick"))
        machine.sleep(30)
        machine.screenshot("05-usb-unplugged")
        if shell_pid("alice") != session_pid:
            finding("user shell gone or restarted after unplugging the USB stick (05-usb-unplugged.png)")
        if coredumps() != before:
            finding("coredump after unplugging a USB stick:\n" + coredumps())

    with subtest("lock and unlock"):
        started_before = conversations()
        opens_before = reauth_opens()
        machine.succeed(f"loginctl lock-session {session_id}")
        # A locked screen came out blanked (black) 30 s after locking.
        machine.sleep(15)
        machine.screenshot("06-locked")
        locked = machine.execute(f"loginctl show-session {session_id} -p LockedHint --value")[1].strip()
        print(f"LockedHint after lock: {locked}")
        if locked != "yes":
            finding(f"LockedHint is {locked!r} after lock-session (06-locked.png)")
        # Raise the curtain and type the password at once, as a user does:
        # under emulation GDM opens the conversation 10 to 30 s later, so
        # the answer waits for its question. This once stalled: Enter before
        # the first mechanism selection blocked it, and PAM never started.
        machine.send_key("esc")
        machine.sleep(5)
        ahead = conversations() == started_before
        print(f"password typed before the conversation started: {ahead}")
        machine.send_chars("${password}\n")
        wait_conversation(started_before, "raising the lock screen curtain", keep_awake=True)
        machine.sleep(5)
        machine.screenshot("07-unlock-prompt")
        print(f"OCR unlock prompt: {screen_text()!r}")
        # PAM and the curtain's fall take their time under emulation: wait on
        # the session's hint rather than a fixed time.
        try:
            machine.wait_until_succeeds(
                f"test $(loginctl show-session {session_id} -p LockedHint --value) = no",
                timeout=300)
        except Exception:
            pass
        machine.sleep(5)
        machine.screenshot("08-unlocked")
        locked = machine.execute(f"loginctl show-session {session_id} -p LockedHint --value")[1].strip()
        print(f"LockedHint after unlock: {locked}")
        if locked != "no":
            finding("still locked after typing the password (08-unlocked.png)")
            if conversations() == started_before:
                finding("the unlock dialog never started a PAM conversation with GDM (no password prompt; 07-unlock-prompt.png)")
        if shell_pid("alice") != session_pid:
            finding("user shell changed pid during lock/unlock")
        # One unlock is one conversation: a cancelled channel reopened is waste
        # and doubles the wait for the password prompt.
        opens = reauth_opens() - opens_before
        print(f"reauthentication channels opened for one unlock: {opens}")
        if opens != 1:
            finding(f"unlocking opened {opens} reauthentication channels; one is enough")

    finish()
  '';
}
