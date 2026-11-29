install_data(
  'backward',
  install_dir: join_paths(gsd_pkgdatadir, 'datetime')
)

sources = files(
  'gsd-datetime-manager.c',
  'gsd-timezone-monitor.c',
  'tz.c',
  'weather-tz.c'
)

sources += gnome.gdbus_codegen(
  'timedated',
  'timedated1-interface.xml',
  interface_prefix: 'org.freedesktop.'
)

cflags += ['-DBINDIR="@0@"'.format(gsd_bindir)]

deps = plugins_deps + [
  geocode_glib_dep,
  gweather_dep,
  libcommon_dep,
  libgeoclue_dep,
  libnotify_dep,
  m_dep,
  polkit_gobject_dep
]

cflags += ['-DGNOMECC_DATA_DIR="@0@"'.format(gsd_pkgdatadir)]


# Part of the single nitronic-daemon process (plugins/meson.build)
plugin_lib = static_library(
  'nitronic-daemon-' + plugin_name + '-plugin',
  sources,
  include_directories: [top_inc, common_inc],
  dependencies: deps,
  c_args: cflags,
)
merged_plugins += {'name': plugin_name, 'lib': plugin_lib, 'deps': deps}

# Standalone binary of just this plugin, built only for its tests
executable(
  'nitronic-daemon-' + plugin_name,
  [files('main.c'), main_helper_sources],
  include_directories: [top_inc, common_inc],
  dependencies: deps,
  c_args: cflags,
  link_whole: plugin_lib,
  build_by_default: false,
)

test_tz_parsing = executable('test-tz-parsing',
  'test-tz-parsing.c',
  include_directories: [top_inc, include_directories('.')],
  dependencies: [glib_dep, m_dep],
  c_args: cflags
)
test('test-tz-parsing', test_tz_parsing)
