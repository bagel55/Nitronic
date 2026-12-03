project('nitronic-shell', 'c',
  version: '51.1',
  meson_version: '>= 1.3.0',
  license: 'GPL-2.0-or-later',
)

split_version = meson.project_version().split('.')

# We depend on a specific version of the libmutter API. The mutter variants of
# the Cogl and Clutter libraries also use this API version.
# The API version is increased each development cycle,
# starting with 0 in 3.23.x
mutter_api_version = '51'

clutter_pc = 'mutter-clutter-' + mutter_api_version
cogl_pc = 'mutter-cogl-' + mutter_api_version
mtk_pc = 'mutter-mtk-' + mutter_api_version
libmutter_pc = 'libmutter-' + mutter_api_version
libmutter_test_pc = 'libmutter-test-' + mutter_api_version

ecal_req = '>= 3.33.1'
eds_req = '>= 3.33.1'
gcr_req = '>= 3.90.0'
gio_req = '>= 2.86.0'
gtk_req = '>= 4.0'
mutter_req = '>= 51.0'
polkit_req = '>= 0.100'
schemas_req = '>= 50.alpha'
systemd_req = '>= 246'
gnome_desktop_req = '>= 40'
pipewire_req = '>= 0.3.49'
pango_req = '>= 1.46.0'
json_glib_req = '>= 1.6'
rsvg_req = '>= 2.46'
glycin_req = '>= 2.0'

nm_req = '>= 1.24'
secret_req = '>= 0.18'

fs = import('fs')
gnome = import('gnome')
i18n  = import('i18n')

prefix = get_option('prefix')

bindir = join_paths(prefix, get_option('bindir'))
datadir = join_paths(prefix, get_option('datadir'))
libdir = join_paths(prefix, get_option('libdir'))
libexecdir = join_paths(prefix, get_option('libexecdir'))
mandir = join_paths(prefix, get_option('mandir'))
sysconfdir = join_paths(prefix, get_option('sysconfdir'))

pkgdatadir = join_paths(datadir, meson.project_name())
pkglibdir = join_paths(libdir, meson.project_name())

autostartdir = join_paths(sysconfdir, 'xdg', 'autostart')
desktopdir = join_paths(datadir, 'applications')
icondir = join_paths(datadir, 'icons')
ifacedir = join_paths(datadir, 'dbus-1', 'interfaces')
localedir = join_paths(datadir, 'locale')
metainfodir = join_paths(datadir, 'metainfo')
schemadir = join_paths(datadir, 'glib-2.0', 'schemas')
servicedir = join_paths(datadir, 'dbus-1', 'services')

keybindings_dep = dependency('gnome-keybindings', required: false)
if keybindings_dep.found()
  keysdir = keybindings_dep.get_variable('keysdir', pkgconfig_define: ['datadir', datadir])
else
  keysdir = join_paths(datadir, 'nitronic-settings', 'keybindings')
endif

atk_bridge_dep = dependency('atk-bridge-2.0')
atspi_dep = dependency('atspi-2')
cairo_dep = dependency('cairo')
ecal_dep = dependency('libecal-2.0', version: ecal_req)
eds_dep = dependency('libedataserver-1.2', version: eds_req)
gcr_dep = dependency('gcr-4', version: gcr_req)
gdk_pixbuf_dep = dependency('gdk-pixbuf-2.0')
gio_dep = dependency('gio-2.0', version: gio_req)
gmodule_dep = dependency('gmodule-2.0', version: gio_req)
gio_unix_dep = dependency('gio-unix-2.0', version: gio_req)
gtk_dep = dependency('gtk4', version: gtk_req)
libxml_dep = dependency('libxml-2.0')
clutter_dep = dependency(clutter_pc, version: mutter_req)
mtk_dep = dependency(mtk_pc, version: mutter_req)
cogl_dep = dependency(cogl_pc, version: mutter_req)
mutter_dep = dependency(libmutter_pc, version: mutter_req)
polkit_dep = dependency('polkit-agent-1', version: polkit_req)
accountsservice_dep = dependency('accountsservice')
gdm_dep = dependency('gdm')
schemas_dep = dependency('gsettings-desktop-schemas', version: schemas_req)
gnome_desktop_dep = dependency('gnome-desktop-4', version: gnome_desktop_req)
gweather_dep = dependency('gweather4')
geoclue_dep = dependency('libgeoclue-2.0')
ibus_dep = dependency('ibus-1.0', version: '>= 1.5.10')
gnome_bg_dep = dependency('gnome-bg-4', version: gnome_desktop_req)
pango_dep = dependency('pango', version: pango_req)
json_glib_dep = dependency('json-glib-1.0', version: json_glib_req)
gudev_dep = dependency('gudev-1.0')
gnome_qr_dep = dependency('gnome-qr-4', version: gnome_desktop_req)
rsvg_dep = dependency('librsvg-2.0', version: rsvg_req)
malcontent_dep = dependency('malcontent-0', version: '>= 0.14.0', required: false)
glycin_dep = dependency('glycin-2', version: glycin_req)

have_fonts = mutter_dep.get_variable('have_fonts') == 'true'
have_xwayland = mutter_dep.get_variable('have_xwayland') == 'true'
if have_xwayland
  x11_dep = dependency('x11')
  xext_dep = dependency('xext')
  xfixes_dep = dependency('xfixes')
endif

if not have_fonts
  error('Shell requires mutter to be built with fonts rendering support')
endif


nm_deps = []
if get_option('networkmanager')
  nm_deps += dependency('libnm', version: nm_req)
  nm_deps += dependency('libsecret-1', version: secret_req)
  nm_deps += dependency('libnma-gtk4')

  have_networkmanager = true
else
  have_networkmanager = false
endif

have_portal_helper = get_option('portal_helper')
if have_portal_helper and not have_networkmanager
  error('Portal helper requires networkmanager support')
endif

if have_portal_helper
  portal_helper_deps = [
    gtk_dep,
    dependency('libadwaita-1'),
    dependency('webkitgtk-6.0'),
  ]
endif

gstreamer_dep = dependency('gstreamer-1.0')

if get_option('camera_monitor')
  libpipewire_dep = dependency('libpipewire-0.3', version: pipewire_req)
  have_pipewire = true
else
  libpipewire_dep = []
  have_pipewire = false
endif

libsystemd_dep = dependency('libsystemd', version: systemd_req, required: false)

if not libsystemd_dep.found()
  libsystemd_dep = dependency('libelogind', required: false)
endif

if not libsystemd_dep.found()
  error('No libsystemd provider found: tried libsystemd and libelogind')
endif

if get_option('systemd')
  if libsystemd_dep.name() == 'libelogind'
    error('systemd option conflicts with elogind libsystemd provider')
  endif

  systemd_dep = dependency('systemd', version: systemd_req)
  systemduserunitdir = systemd_dep.get_variable('systemduserunitdir',
    pkgconfig_define: ['prefix', prefix])
  have_systemd = true
else
  have_systemd = false
endif

if get_option('man')
  rst2man = find_program('rst2man')
  subdir('man')
endif

have_asan_tests = get_option('b_sanitize') == 'address'

mutter_pkglibdir = mutter_dep.get_variable('pkglibdir')
python = find_program('python3')
generate_app_list = find_program('build-aux/generate-app-list.py')

cc = meson.get_compiler('c')

m_dep = cc.find_library('m', required: false)

cdata = configuration_data()
cdata.set_quoted('GETTEXT_PACKAGE', meson.project_name())
cdata.set_quoted('VERSION', meson.project_version())
cdata.set_quoted('PACKAGE_VERSION', meson.project_version())

cdata.set('HAVE_NETWORKMANAGER', have_networkmanager)
cdata.set('HAVE_PIPEWIRE', have_pipewire)
cdata.set('HAVE_SYSTEMD', have_systemd)
cdata.set('HAVE_PORTAL_HELPER', have_portal_helper)
cdata.set('HAVE_SD_HWDB', cc.has_header('systemd/sd-hwdb.h', dependencies: libsystemd_dep))
cdata.set('HAVE_XWAYLAND', have_xwayland)
cdata.set('HAVE_MALCONTENT', malcontent_dep.found())
# The apps of the default app grid folders, as GVariant string arrays
cdata.set_quoted('UTILITIES_FOLDER_APPS', run_command(
  generate_app_list, 'data/default-apps/utilities-folder.txt',
  check: true,
).stdout().strip().replace('\n', ' '))
cdata.set_quoted('SYSTEM_FOLDER_APPS', run_command(
  generate_app_list, 'data/default-apps/system-folder.txt',
  check: true,
).stdout().strip().replace('\n', ' '))

cdata.set('HAVE_FDWALK', cc.has_function('fdwalk'))
cdata.set('HAVE_MALLINFO', cc.has_function('mallinfo'))
cdata.set('HAVE_MALLINFO2', cc.has_function('mallinfo2'))
cdata.set('HAVE_SYS_RESOURCE_H', cc.has_header('sys/resource.h'))
cdata.set('HAVE__NL_TIME_FIRST_WEEKDAY',
  cc.has_header_symbol('langinfo.h', '_NL_TIME_FIRST_WEEKDAY')
)

cdata.set('HAVE_FDWALK',
          cc.has_function('fdwalk')
)

polkit_has_autocleanup = cc.compiles(
'''
  #define POLKIT_AGENT_I_KNOW_API_IS_SUBJECT_TO_CHANGE
  #include <polkitagent/polkitagent.h>
  void main(void) { g_autoptr(PolkitAgentListener) agent = NULL; }
''',
  dependencies: polkit_dep)
cdata.set('HAVE_POLKIT_AUTOCLEANUP', polkit_has_autocleanup)

buildtype = get_option('buildtype')
if buildtype != 'plain'
  gs_c_args = [
    '-fno-omit-frame-pointer',
    '-mno-omit-leaf-frame-pointer',
    '-fno-strict-aliasing',
    '-Wpointer-arith',
    '-Wmissing-declarations',
    '-Wimplicit-function-declaration',
    '-Wformat=2',
    '-Wformat-nonliteral',
    '-Wformat-security',
    '-Wstrict-prototypes',
    '-Wmissing-prototypes',
    '-Wnested-externs',
    '-Wold-style-definition',
    '-Wundef',
    '-Wunused',
    '-Wcast-align',
    '-Wmissing-noreturn',
    '-Wmissing-format-attribute',
    '-Wmissing-include-dirs',
    '-Wlogical-op',
    '-Wignored-qualifiers',
    '-Werror=redundant-decls',
    '-Werror=implicit',
    '-Werror=nonnull',
    '-Werror=init-self',
    '-Werror=main',
    '-Werror=missing-braces',
    '-Werror=sequence-point',
    '-Werror=return-type',
    '-Werror=trigraphs',
    '-Werror=array-bounds',
    '-Werror=write-strings',
    '-Werror=address',
    '-Werror=int-to-pointer-cast',
    '-Werror=pointer-to-int-cast',
    '-Werror=empty-body',
    '-Werror=write-strings',
  ]


  if get_option('debug')
    gs_c_args += [
      '-DG_ENABLE_DEBUG',
    ]
  else
    gs_c_args += [
      '-DG_DISABLE_ASSERT',
      '-DG_DISABLE_CAST_CHECKS',
    ]
  endif

  supported_gs_c_args = cc.get_supported_arguments(gs_c_args)
  add_project_arguments(supported_gs_c_args, language: 'c')
endif

config_h = configure_file(
  input: 'config.h.meson',
  output: 'config.h',
  configuration: cdata
)

conf_inc = include_directories('.')

libgvc = subproject('gvc',
  default_options: [
    'package_name=' + meson.project_name(),
    'package_version=' + meson.project_version(),
    'pkgdatadir=' + pkgdatadir,
    'pkglibdir=' + pkglibdir,
    'static=false',
    'introspection=@0@'.format(get_option('gtk_doc')),
    'alsa=false'
  ]
)
if get_option('gtk_doc')
  libgvc_gir = libgvc.get_variable('libgvc_gir')
endif
libgvc_dep = libgvc.get_variable('libgvc_dep')

# The shell's automation suite and St's theme test run on mutter's test
# library, which Nitronic's compositor package doesn't build; the unit tests
# need only the shell.
mutter_test_dep = dependency('', required: false)
if get_option('tests')
  mutter_test_dep = dependency(libmutter_test_pc, version: mutter_req, required: false)
  if not mutter_test_dep.found()
    message('@0@ not found: the shell and St suites are skipped, the unit tests still build'.format(libmutter_test_pc))
  endif

  common_test_env = environment()
  # The shell's schema from the build, beside gsettings-desktop-schemas' own
  # (the break and time-limits tests read them; under Nix they sit in a
  # per-package folder below the prefix)
  desktop_schemas_dir = run_command(python, '-c', '''
import pathlib, sys
for f in sorted(pathlib.Path(sys.argv[1], 'share').glob('**/org.gnome.desktop.break-reminders.gschema.xml')):
    print(f.parent); break
''', schemas_dep.get_variable('prefix'), check: true).stdout().strip()
  if desktop_schemas_dir == ''
    error('gsettings-desktop-schemas\' schemas not found below its prefix; the unit tests need them')
  endif
  common_test_env.set('GSETTINGS_SCHEMA_DIR', meson.project_build_root() / 'data', desktop_schemas_dir)
  common_test_env.set('GSETTINGS_BACKEND', 'memory')
  common_test_env.set('XDG_CURRENT_DESKTOP', '')
  if have_asan_tests
    asan_options = [
      'halt_on_error=1',
      'abort_on_error=1',
      'detect_leaks=0',
      'verify_asan_link_order=0',
    ]
    common_test_env.set('ASAN_OPTIONS', ':'.join(asan_options))
    common_test_env.set('LD_PRELOAD', mutter_pkglibdir / 'libasan-preloader.so')
  endif


  add_test_setup('default',
    is_default: true,
    env: common_test_env,
  )
endif

po_dir = join_paths(meson.current_source_dir(), 'po')

subdir('data')
subdir('src')
subdir('po')

# Fails when shell/src drifts from the conventions in .claude/rules/shell.md;
# needs no build, so it runs with tests off too (meson test conventions)
test('conventions', python,
  args: [files('tests/conventions.py'), '--self-test', meson.current_source_dir() / 'src'],
  suite: 'conventions',
)

if get_option('tests')
  subdir('tests')
endif

# The shell's automation tests that need no libmutter-test, installed so a
# packaged build (the sanitizer variant) can run them with --automation-module.
if get_option('automation_tests')
  foreach name : ['minimal', 'basic', 'fittsy', 'easeReplace', 'tour', 'core', 'loginReauth', 'fadeInterrupt', 'lifetimes', 'completions']
    shared_module(name, 'tests/shell/@0@.c'.format(name),
      include_directories: [conf_inc, include_directories('src')],
      dependencies: [libshell_dep, mutter_dep, gio_dep, json_glib_dep],
      name_prefix: '',
      install: true,
      install_dir: pkglibdir / 'tests',
    )
  endforeach
endif

if get_option('gtk_doc')
  subdir('docs/reference')
endif

gnome.post_install(
  glib_compile_schemas: true,
  gtk_update_icon_cache: true
)

meson.add_dist_script('build-aux/generate-stylesheets.py')
meson.add_dist_script('build-aux/check-version.py', meson.project_version(), 'NEWS')

summary_options = {
  'have_xwayland': have_xwayland,
  'camera_monitor': get_option('camera_monitor'),
  'networkmanager': get_option('networkmanager'),
  'systemd': get_option('systemd'),
  'man': get_option('man'),
  'gtk_doc': get_option('gtk_doc'),
}

summary_build = {
  'buildtype': get_option('buildtype'),
  'debug': get_option('debug'),
}

summary_dirs = {
  'prefix': get_option('prefix'),
  'bindir': get_option('bindir'),
  'libdir': get_option('libdir'),
  'libexecdir': get_option('libexecdir'),
  'datadir': get_option('datadir'),
  'sysconfdir': get_option('sysconfdir'),
}

if get_option('man')
  summary_dirs += { 'mandir': get_option('mandir') }
endif

summary(summary_dirs, section: 'Directories')
summary(summary_build, section: 'Build Configuration')
summary(summary_options, section: 'Build Options')
