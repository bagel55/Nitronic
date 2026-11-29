sources = files(
  'gnome-datetime-source.c',
  'gsd-color-calibrate.c',
  'gsd-color-manager.c',
  'gsd-color-state.c',
  'gsd-night-light.c',
  'gsd-night-light-common.c'
)

deps = plugins_deps + [
  colord_dep,
  libgeoclue_dep,
  libnotify_dep,
  libcommon_dep,
  m_dep,
]

cflags += ['-DBINDIR="@0@"'.format(gsd_bindir)]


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

sources = files(
  'gcm-self-test.c',
  'gnome-datetime-source.c',
  'gsd-night-light.c',
  'gsd-night-light-common.c'
)

test_unit = 'gcm-self-test'

exe = executable(
  test_unit,
  sources,
  include_directories: top_inc,
  dependencies: deps,
  c_args: '-DTESTDATADIR="@0@"'.format(join_paths(meson.current_source_dir(), 'test-data'))
)

envs = ['GSETTINGS_SCHEMA_DIR=@0@'.format(join_paths(meson.project_build_root(), 'data'))]
test(test_unit, exe, env: envs)
