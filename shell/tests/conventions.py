#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Checks shell/src against the conventions in .claude/rules/shell.md that
# earlier cleanups fixed by hand and that drifted back each time: a failing
# line names the file, the line and the rule. Run by `meson test conventions`
# and `nix build .#checks.x86_64-linux.conventions`.
#
#   conventions.py [--self-test] [SRC]
#
# --self-test first runs the rules over embedded snippets that each break one
# rule and must be flagged (and one that breaks none), so a loosened pattern
# fails here instead of passing everything quietly.

import collections
import pathlib
import re
import sys

# Separate programs that don't link libshell, so can't reach
# shell_util_lookup_dbus_interface (): they include their interface as a header
# generated from the same file (dbus_interface_header in src/meson.build).
OWN_PROCESSES = ('calendar-server/', 'dbus-services/',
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
    'Mount dialogs', 'Mount operation handler', 'Network', 'Network dialogs', 'Settings launcher',
    'Notification daemon', 'Notifications', 'Notifications service', 'On-screen keyboard',
    'Overview', 'Pad OSD', 'Pad OSD service', 'Parental controls', 'Perf log',
    'Permission dialogs', 'Polkit agent', 'Polkit dialog', 'Popup menu', 'Portal helper',
    'SSSD login', 'Screen shield', 'Screen time', 'Screen transition', 'Screencast service',
    'Screensaver service', 'Screenshot', 'Screenshot UI', 'Screenshot service', 'Search',
    'Session mode', 'Shell', 'Shell D-Bus', 'Status indicators', 'Swipe tracker',
    'System actions', 'System dialogs', 'Thunderbolt', 'Time change source', 'Time limits',
    'Top bar', 'User verifier', 'Volume', 'Wall clock', 'Window manager',
}

# Files with no JavaScript counterpart in GNOME Shell: kept from its C
# (src/*.c), from other projects, or Nitronic's own. Every other .c file names
# the js/ file it replaces ("Replaces js/ui/x.js." or "Part of js/ui/x.js").
NATIVE = {
    'main.c', 'shell-app-cache.c', 'shell-app-system.c', 'shell-app-usage.c', 'shell-app.c',
    'shell-blur-effect.c', 'shell-blur-manager.c', 'shell-camera-monitor.c',
    'shell-edge-drag-gesture.c', 'shell-global.c', 'shell-invert-lightness-effect.c',
    'shell-keyring-prompt.c', 'shell-mime-sniffer.c', 'shell-mount-operation.c', 'shell-network-agent.c',
    'shell-panel-autohide.c', 'shell-perf-helper.c', 'shell-perf-log.c', 'shell-plugin.c',
    'shell-polkit-authentication-agent.c', 'shell-screen-transition.c',
    'shell-screencast-error.c', 'shell-screenshot.c', 'shell-secure-text-buffer.c',
    'shell-square-bin.c', 'shell-stack.c', 'shell-tiling-manager.c',
    'shell-time-change-source.c', 'shell-tray-area.c', 'shell-tray-item.c', 'shell-util.c',
    'shell-wall-clock.c',
    'shell-window-preview-layout.c', 'shell-window-tracker.c',
    'shell-workspace-background.c',
}
NATIVE_DIRS = ('calendar-server/',)

# Identical static bodies shorter than this are idioms, not shared logic.
MIN_SHARED_BODY = 120

STRING = r'"(?:[^"\\\n]|\\.)*"'
# Logging calls and where their format string sits. g_printerr is left out on
# purpose: the shell uses it only for command-line and startup errors printed
# before logging is up, not for log lines.
LOG = re.compile(r'\b(?:g_(?:warning|warning_once|message|debug|critical|info)\s*\(\s*'
                 r'|g_log\s*\(\s*[^,;]+,\s*[^,;]+,\s*)(' + STRING + r')?')
PART = re.compile(r'"([^":%]+): ')
# Any string literal that holds a D-Bus <node>, whatever comes before it in the
# literal (an <?xml?> prolog, a doctype, whitespace).
INLINE_XML = re.compile(r'"(?:[^"\\\n]|\\.)*?<node\b')
HEADER = re.compile(r'/\* SPDX[^\n]*\n(/\*.*?\*/)', re.S)
# "Replaces" / "Part of" followed, within the same sentence, by a js/ path.
REPLACES = re.compile(r'\b(?:Replaces|Part of)\s(?:[^.]|\.(?=\S))*?\bjs/[\w/-]+\.js\b', re.S)
# A static function definition, any layout: return type and name on one line
# or two, the brace on its own line or not.
STATIC_DEF = re.compile(r'^static\b[^;{}()=#]*?\b(\w+)\s*\(([^()]*)\)\s*\{', re.M)
GLOBAL_ONLY = [
    (re.compile(r'"scale-factor"\s*,\s*&|st_theme_context_get_scale_factor\s*\('),
     'scale factor read by hand: use shell_global_get_scale_factor ()'),
    (re.compile(r'meta_compositor_get_laters\s*\('),
     'laters looked up by hand: use shell_global_get_laters ()'),
]

# Wrapper detection: a body made only of getter calls, casts, locals assigned
# from them and a return, whose returned value is one of ShellGlobal's own
# getters or the layout manager's ui group (WRAPPED, after casts), or a meta_* chain that rebuilds one
# (REBUILT). Helpers that derive something further (a seat, a monitor
# manager) from a global are shared logic, not wrappers, and stay.
WRAPPED = re.compile(r'shell_global_get_\w+|st_theme_context_get_for_stage|shell_layout_manager_get_ui_group')
REBUILT = re.compile(r'meta_display_get_workspace_manager \(shell_global_get_display\b')
ALLOWED_CALL = re.compile(r'shell_global_get(?:_\w+)?|meta_\w+|st_theme_context_get_for_stage|'
                          r'\w+_get_\w+|[A-Z][A-Z0-9_]*')
CALL = re.compile(r'\b(\w+)\s*\(')
CAST = re.compile(r'[A-Z][A-Z0-9_]*\s*\((.*)\)')
STATEMENT = re.compile(r'(return\s+|(?:const\s+)?\w+\s*\*?\s*(\w+)\s*=\s*|(\w+)\s*=\s*)?([\w\s*()]+)')


# A timeout or idle source is named ("[nitronic-shell] <what>") by the next
# statement, or by wrapping the call in g_source_set_name_by_id ().
SOURCE_ADD = re.compile(r'\bg_(?:timeout_add(?:_seconds)?(?:_full|_once)?|idle_add(?:_full|_once)?)\s*\(')
NAMED = re.compile(r'\s*g_source_set_(?:name_by_id|static_name|name)\s*\(')


def statement_end(text, i):
    """Index of the ';' closing the statement whose call opened just before i."""
    depth = 1
    while i < len(text):
        c = text[i]
        if c == '"':
            end = re.compile(STRING).match(text, i)
            i = end.end() if end else i + 1
            continue
        depth += {'(': 1, ')': -1}.get(c, 0)
        if c == ';' and depth <= 0:
            return i
        i += 1
    return i


def unnamed_sources(text):
    for m in SOURCE_ADD.finditer(text):
        line = text[text.rfind('\n', 0, m.start()) + 1:m.start()]
        if 'g_source_set_name_by_id (' in line:
            continue
        if not NAMED.match(text, statement_end(text, m.end()) + 1):
            yield m.start()


def function_bodies(text):
    """Yield (start, name, params, body) for each static function definition."""
    for m in STATIC_DEF.finditer(text):
        depth, i = 1, m.end()
        while depth and i < len(text):
            c = text[i]
            if c == '"' or c == "'":
                end = re.compile(r"'(?:[^'\\\n]|\\.)*'" if c == "'" else STRING).match(text, i)
                i = end.end() if end else i + 1
                continue
            if text.startswith('/*', i):
                close = text.find('*/', i + 2)
                i = len(text) if close < 0 else close + 2
                continue
            depth += {'{': 1, '}': -1}.get(c, 0)
            i += 1
        yield m.start(), m.group(1), m.group(2).strip(), text[m.end():i - 1]


def normalize(body):
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    body = re.sub(r'//[^\n]*', '', body)
    return re.sub(r'\s+', ' ', body).strip()


def is_wrapper(params, body):
    if params not in ('', 'void'):
        return False
    if re.search(r'[{}"?:&|!<>+\-/%\[\],]|\b(?:if|for|while|switch|static)\b', body):
        return False
    calls = CALL.findall(body)
    if not calls or not all(ALLOWED_CALL.fullmatch(c) for c in calls):
        return False
    locals_, returned = {}, None
    for s in (s.strip() for s in body.split(';')):
        if not s:
            continue
        m = STATEMENT.fullmatch(s)
        if not m or returned is not None:
            return False
        expr = m.group(4).strip()
        if m.group(1) and m.group(1).startswith('return'):
            returned = expr
        else:
            locals_[m.group(2) or m.group(3)] = expr
    while returned in locals_:
        returned = locals_.pop(returned)
    while returned and (cast := CAST.fullmatch(returned)):
        returned = cast.group(1).strip()
    if not returned:
        return False
    if REBUILT.match(returned):
        return True
    outer = CALL.match(returned)
    return bool(outer and WRAPPED.fullmatch(outer.group(1)))


def check(files):
    """files: iterable of (relative path, text). Returns a list of problems."""
    problems = []
    bodies = collections.defaultdict(list)

    def report(rel, text, pos, rule):
        line = text.count('\n', 0, pos) + 1
        problems.append(f'{rel}:{line}: {rule}')

    for rel, text in files:
        for m in INLINE_XML.finditer(text):
            report(rel, text, m.start(), 'inline D-Bus XML: add the interface to shell/data/dbus-interfaces '
                   'and ' + ('include the header dbus_interface_header generates from it'
                             if rel.startswith(OWN_PROCESSES) else 'use shell_util_lookup_dbus_interface ()'))

        if rel != 'shell-global.c':
            for pattern, rule in GLOBAL_ONLY:
                for m in pattern.finditer(text):
                    report(rel, text, m.start(), rule)

        for m in LOG.finditer(text):
            fmt = m.group(1)
            part = PART.match(fmt) if fmt else None
            if not part or part.group(1) not in PARTS:
                report(rel, text, m.start(), 'log line must open with "Part: " (a name in PARTS in this script)')

        if rel.endswith('.c') and rel not in NATIVE and not rel.startswith(NATIVE_DIRS):
            header = HEADER.match(text)
            if not header or not REPLACES.search(header.group(1)):
                report(rel, text, 0, 'header names no js/ file it replaces (or list the file in NATIVE)')

        for pos in unnamed_sources(text):
            report(rel, text, pos, 'unnamed GSource: name it "[nitronic-shell] <what>" with g_source_set_name_by_id ()')

        for start, name, params, raw in function_bodies(text):
            body = normalize(raw)
            if is_wrapper(params, body):
                report(rel, text, start, f'{name} () wraps a shared getter: call it directly')
            if len(body) >= MIN_SHARED_BODY:
                bodies[body].append((rel, text, start, name))

    for body, defs in bodies.items():
        if len({rel for rel, *_ in defs}) > 1:
            names = ', '.join(f'{rel}:{name}' for rel, _, _, name in defs)
            for rel, text, pos, name in defs:
                report(rel, text, pos, f'{name} has the same body as another file\'s ({names}): share one')
    return problems


HDR = '/* SPDX-License-Identifier: GPL-2.0-or-later */\n/*\n * A part. Replaces js/ui/x.js.\n */\n'

# Each snippet breaks one rule; the value is a phrase its problem must contain.
BAD = {
    'one-line wrapper': (HDR + 'static ClutterStage *stage (void) { return shell_global_get_stage '
                         '(shell_global_get ()); }\n', 'wraps a shared getter'),
    'two-line wrapper': (HDR + 'static MetaDisplay *\nget_display (void)\n{\n  return '
                         'shell_global_get_display (shell_global_get ());\n}\n', 'wraps a shared getter'),
    'wrapper via local': (HDR + 'static MetaBackend *\nbackend (void)\n{\n  ShellGlobal *global = '
                          'shell_global_get ();\n  MetaBackend *b = shell_global_get_backend (global);\n\n'
                          '  return b;\n}\n', 'wraps a shared getter'),
    'meta chain rebuilding a getter': (HDR + 'static MetaWorkspaceManager *\nwm (void)\n{\n  return '
                                       'meta_display_get_workspace_manager (shell_global_get_display '
                                       '(shell_global_get ()));\n}\n', 'wraps a shared getter'),
    'ui group wrapper': (HDR + 'static ClutterActor *\nui_group (void)\n{\n  return '
                         'shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());\n}\n',
                         'wraps a shared getter'),
    'unnamed timeout': (HDR + 'void f (Self *self)\n{\n  self->id = g_timeout_add_once (10, cb, self);\n'
                        '  other (self);\n}\n', 'unnamed GSource'),
    'unnamed idle, dropped id': (HDR + 'void f (void)\n{\n  g_idle_add_full (G_PRIORITY_DEFAULT, cb,\n'
                                 '                   g_object_ref (x), g_object_unref);\n}\n', 'unnamed GSource'),
    'wrapper with cast': (HDR + 'static ClutterActor *stage_actor (void)\n{\n  return CLUTTER_ACTOR '
                          '(shell_global_get_stage (shell_global_get ()));\n}\n', 'wraps a shared getter'),
    'scale factor across lines': (HDR + 'static void f (StThemeContext *c)\n{\n  int scale;\n  '
                                  'g_object_get (c, "scale-factor",\n                &scale, NULL);\n}\n',
                                  'scale factor read by hand'),
    'laters': (HDR + 'void f (MetaCompositor *c) { meta_compositor_get_laters (c); }\n',
               'laters looked up by hand'),
    'g_warning_once': (HDR + 'void f (void) { g_warning_once ("no part here"); }\n', 'log line must open'),
    'g_log': (HDR + 'void f (void) { g_log (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "no part: %s", "x"); }\n',
              'log line must open'),
    'g_warning bare message': (HDR + 'void f (GError *e) { g_warning ("%s", e->message); }\n',
                               'log line must open'),
    'xml prolog then node': (HDR + 'static const char xml[] = "<?xml version=\\"1.0\\"?><node>'
                             '<interface name=\\"a.b\\"/></node>";\n', 'inline D-Bus XML'),
    'node in a header': ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n#define IFACE "<node/>"\n',
                         'inline D-Bus XML'),
    'replaces nothing': ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n/*\n * Helpers. Replaces '
                         'nothing.\n */\n', 'header names no js/ file'),
    'no description': ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n#include "x.h"\n',
                       'header names no js/ file'),
}
BAD_NAMES = {'node in a header': 'shell-probe.h'}

GOOD = HDR.replace('Replaces js/ui/x.js', 'Replaces Layout.MonitorConstraint in\n * js/ui/layout.js') + '''
static int
compute (int a)
{
  return a * 2;
}

static MetaMonitorManager *
monitor_manager (void)
{
  return meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));
}

static MetaDisplay *
display_for (ShellGlobal *global)
{
  return shell_global_get_display (global);
}

static void
schedule (Self *self)
{
  self->id = g_timeout_add_seconds (1, tick, self);
  g_source_set_name_by_id (self->id, "[nitronic-shell] tick");
  g_source_set_name_by_id (g_idle_add_once (run, NULL),
                           "[nitronic-shell] run");
}

static void
log_it (GError *error)
{
  int scale = shell_global_get_scale_factor (shell_global_get ());
  g_warning ("Layout: couldn't do it: %s", error->message);
  g_log (G_LOG_DOMAIN, G_LOG_LEVEL_DEBUG, "Overview: %d", scale);
  g_printerr ("Usage: nitronic-shell [OPTION...]\\n");
}
'''


def self_test():
    failures = []
    for label, (text, rule) in BAD.items():
        rel = BAD_NAMES.get(label, 'shell-probe.c')
        found = check([(rel, text)])
        if not any(rule in p for p in found):
            failures.append(f'self-test: "{label}" not flagged for "{rule}" (got {found})')
    found = check([('shell-probe.c', GOOD)])
    if found:
        failures.append(f'self-test: conforming snippet flagged: {found}')
    pot_cases = {
        'unlisted _()': ([('src/a.c', 'f (_("Hi"));')], '', 'doesn\'t list it'),
        'unlisted C_()': ([('src/a.c', 'f (C_("ctx", "Hi"));')], '# src/a.c\n', 'doesn\'t list it'),
        'unlisted ngettext': ([('src/a.c', 'ngettext ("%d day", "%d days", n)')], '', 'doesn\'t list it'),
        'stale entry': ([('src/a.c', 'g_strdup ("Hi");')], 'src/a.c\n', 'no translatable strings'),
    }
    for label, (files, pot, rule) in pot_cases.items():
        found = check_potfiles(files, pot)
        if not any(rule in p for p in found):
            failures.append(f'self-test: POTFILES "{label}" not flagged for "{rule}" (got {found})')
    found = check_potfiles([('src/a.c', 'f (_("Hi")); g (N_("Yo"));'), ('src/b.c', 'f (my_func ("x"));')],
                           '# header\nsrc/a.c\ndata/x.xml\n')
    if found:
        failures.append(f'self-test: POTFILES conforming case flagged: {found}')
    return failures


# A call that marks a string for translation (a literal follows the paren)
TRANSLATABLE = re.compile(r'(?<![\w.>])(?:_|N_|C_|NC_|Q_|ngettext|g_dngettext)\s*\(\s*(?:"|[A-Z_]+\s*,\s*")')


def check_potfiles(files, potfiles):
    """files: (path relative to the shell's root, text) for every C file in src/.
    potfiles: POTFILES.in's text. Every file with translatable strings must be
    listed, and every src/ entry must still have some, or a pot regeneration
    drops those strings' translations."""
    listed = {line.strip() for line in potfiles.splitlines()
              if line.strip() and not line.startswith('#')}
    problems = []
    seen = set()
    for rel, text in files:
        if TRANSLATABLE.search(text):
            seen.add(rel)
            if rel not in listed:
                problems.append(f'{rel}: has translatable strings but po/POTFILES.in doesn\'t list it')
    for rel in sorted(listed):
        if rel.startswith('src/') and rel not in seen:
            problems.append(f'po/POTFILES.in: lists {rel}, which has no translatable strings (or is gone)')
    return problems


def all_c_files(src):
    for path in sorted([*src.rglob('*.c'), *src.rglob('*.h')]):
        yield 'src/' + path.relative_to(src).as_posix(), path.read_text(errors='replace')


def source_files(src):
    # St and the GtkAction* files are libraries kept with their own conventions.
    for path in sorted([*src.rglob('*.c'), *src.rglob('*.h')]):
        rel = path.relative_to(src).as_posix()
        if rel.startswith('st/') or rel.startswith('gtkaction'):
            continue
        yield rel, path.read_text(errors='replace')


def main(argv):
    args = argv[1:]
    problems = []
    if '--self-test' in args:
        args.remove('--self-test')
        problems += self_test()
    potfiles = None
    if '--potfiles' in args:
        i = args.index('--potfiles')
        potfiles = pathlib.Path(args[i + 1])
        del args[i:i + 2]
    src = pathlib.Path(args[0] if args else pathlib.Path(__file__).parent.parent / 'src')
    problems += check(source_files(src))
    potfiles = potfiles or src.parent / 'po' / 'POTFILES.in'
    problems += check_potfiles(all_c_files(src), potfiles.read_text())
    for p in problems:
        print(p)
    if problems:
        print(f'{len(problems)} convention problem(s); see .claude/rules/shell.md', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
