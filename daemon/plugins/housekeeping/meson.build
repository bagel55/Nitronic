common_files = files(
  'gsd-disk-space.c',
  'gsd-disk-space-helper.c'
)

sources = common_files + files(
  'gsd-housekeeping-manager.c',
  'gsd-systemd-notify.c'
)

deps = plugins_deps + [
  gio_unix_dep,
  libcommon_dep,
  libnotify_dep
]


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

programs = [
  'gsd-disk-space-test',
  'gsd-empty-trash-test',
  'gsd-purge-temp-test'
]

foreach program: programs
  executable(
    program,
    common_files + [program + '.c'],
    include_directories: top_inc,
    dependencies: deps
  )
endforeach
