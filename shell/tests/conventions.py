#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Checks shell/src against the conventions in .claude/rules/shell.md that
# earlier cleanups fixed by hand and that drifted back each time: a failing
# line names the file, the line and the rule. Run by `meson test conventions`.

import collections
import pathlib
import re
import sys

SRC = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent.parent / 'src')

# St and the GtkAction* files are libraries kept with their own conventions.
def checked_files():
    for path in sorted(SRC.rglob('*.c')):
        rel = path.relative_to(SRC).as_posix()
        if rel.startswith('st/') or rel.startswith('gtkaction'):
            continue
        yield rel, path.read_text(errors='replace')

# Separate programs that don't link libshell, so can't reach
# shell_util_lookup_dbus_interface (): they keep their interface inline.
OWN_PROCESSES = ('calendar-server/', 'dbus-services/', 'hotplug-sniffer/',
                 'nitronic-shell-portal-helper.c', 'shell-perf-helper.c')

# The parts a log line may open with ("Part: ..."), in plain words. A new part
# of the shell adds its name here.
PARTS = {
    'Access portal', 'Accessibility', 'Animation', 'App grid', 'App menu', 'App usage',
    'Apps', 'Audio device selection', 'Auth prompt', 'Automation', 'Automount',
    'Background', 'Background apps', 'Bar level', 'Bluetooth', 'Blur effect',
    'Break manager', 'Break reminders', 'Brightness', 'Calendar', 'Calendar server',
    'Camera monitor', 'Components', 'D-Bus service', 'Date menu', 'Deferred work',
    'End session dialog', 'Geoclue agent', 'Icon grid', 'Input sources',
    'Introspection service', 'Keyring dialog', 'Keyring prompt', 'Layout', 'Location',
    'Login devices', 'Login dialog', 'Login manager', 'Login options', 'Magnifier',
    'Media player', 'Message list', 'Message tray', 'Modal dialog', 'Modem',
    'Mount dialogs', 'Mount operation handler', 'Network', 'Network dialogs',
    'Notification daemon', 'Notifications', 'Notifications service', 'On-screen keyboard',
    'Overview', 'Pad OSD', 'Pad OSD service', 'Parental controls', 'Perf log',
    'Permission dialogs', 'Polkit agent', 'Polkit dialog', 'Popup menu', 'Portal helper',
    'SSSD login', 'Screen shield', 'Screen time', 'Screen transition', 'Screencast service',
    'Screensaver service', 'Screenshot', 'Screenshot UI', 'Screenshot service', 'Search',
    'Session mode', 'Shell', 'Shell D-Bus', 'Status indicators', 'Swipe tracker',
    'System actions', 'System dialogs', 'Thunderbolt', 'Time change source', 'Time limits',
    'Top bar', 'User verifier', 'Volume', 'Window manager',
}

# Files with no JavaScript counterpart in GNOME Shell: kept from its C
# (src/*.c), from other projects, or Nitronic's own. Every other file names the
# js/ file it replaces ("Replaces js/ui/x.js." or "Part of js/ui/x.js").
NATIVE = {
    'main.c', 'shell-app-cache.c', 'shell-app-system.c', 'shell-app-usage.c', 'shell-app.c',
    'shell-blur-effect.c', 'shell-blur-manager.c', 'shell-camera-monitor.c',
    'shell-edge-drag-gesture.c', 'shell-global.c', 'shell-invert-lightness-effect.c',
    'shell-keyring-prompt.c', 'shell-mount-operation.c', 'shell-network-agent.c',
    'shell-panel-autohide.c', 'shell-perf-helper.c', 'shell-perf-log.c', 'shell-plugin.c',
    'shell-polkit-authentication-agent.c', 'shell-screen-transition.c',
    'shell-screencast-error.c', 'shell-screenshot.c', 'shell-secure-text-buffer.c',
    'shell-square-bin.c', 'shell-stack.c', 'shell-tiling-manager.c',
    'shell-time-change-source.c', 'shell-tray-area.c', 'shell-tray-item.c', 'shell-util.c',
    'shell-window-preview-layout.c', 'shell-window-tracker.c', 'shell-wm.c',
    'shell-workspace-background.c',
}
NATIVE_DIRS = ('calendar-server/', 'hotplug-sniffer/')

# Identical static bodies shorter than this are idioms, not shared logic.
MIN_SHARED_BODY = 120

problems = []

def report(rel, text, pos, rule):
    line = text.count('\n', 0, pos) + 1
    problems.append(f'{rel}:{line}: {rule}')

LOG = re.compile(r'\bg_(?:warning|message|debug|critical|info)\s*\(\s*("(?:[^"\\]|\\.)*")?')
PART = re.compile(r'"([^":%]+): ')
STATIC_FN = re.compile(r'^static [^\n;{}()]*\n(\w+) \(([^)]*)\)\n\{\n(.*?)\n\}\n', re.S | re.M)
WRAPPER = re.compile(r'return (?:CLUTTER_ACTOR \()?(?:shell_global_get_(?:stage|display|backend) '
                     r'\(shell_global_get \(\)\)|st_theme_context_get_for_stage \(shell_global_get_stage '
                     r'\(shell_global_get \(\)\)\))\)?;')
GLOBAL_ONLY = [
    (re.compile(r'"scale-factor", &|st_theme_context_get_scale_factor \('),
     'scale factor read by hand: use shell_global_get_scale_factor ()'),
    (re.compile(r'meta_compositor_get_laters \('),
     'laters looked up by hand: use shell_global_get_laters ()'),
]
bodies = collections.defaultdict(list)

for rel, text in checked_files():
    if not rel.startswith(OWN_PROCESSES):
        for m in re.finditer(r'"\s*<node', text):
            report(rel, text, m.start(), 'inline D-Bus XML: add the interface to shell/data/dbus-interfaces '
                   'and use shell_util_lookup_dbus_interface ()')

    if rel != 'shell-global.c':
        for pattern, rule in GLOBAL_ONLY:
            for m in pattern.finditer(text):
                report(rel, text, m.start(), rule)

    for m in LOG.finditer(text):
        fmt = m.group(1)
        part = PART.match(fmt) if fmt else None
        if not part or part.group(1) not in PARTS:
            report(rel, text, m.start(), 'log line must open with "Part: " (a name in PARTS in this script)')

    header = re.match(r'/\* SPDX[^\n]*\n(/\*.*?\*/)', text, re.S)
    if rel not in NATIVE and not rel.startswith(NATIVE_DIRS):
        if not header or not re.search(r'Replaces\s|Part of\s', header.group(1)):
            report(rel, text, 0, 'header names no js/ file it replaces (or list the file in NATIVE)')

    for m in STATIC_FN.finditer(text):
        body = re.sub(r'\s+', ' ', re.sub(r'/\*.*?\*/', '', m.group(3), flags=re.S)).strip()
        if m.group(2) == 'void' and WRAPPER.fullmatch(body):
            report(rel, text, m.start(), f'{m.group(1)} () wraps a ShellGlobal getter: call it directly')
        if len(body) >= MIN_SHARED_BODY:
            bodies[body].append((rel, text, m.start(), m.group(1)))

for body, defs in bodies.items():
    if len({rel for rel, *_ in defs}) > 1:
        names = ', '.join(f'{rel}:{name}' for rel, _, _, name in defs)
        for rel, text, pos, name in defs:
            report(rel, text, pos, f'{name} has the same body as another file\'s ({names}): share one')

for p in problems:
    print(p)
if problems:
    print(f'{len(problems)} convention problem(s); see .claude/rules/shell.md', file=sys.stderr)
    sys.exit(1)
