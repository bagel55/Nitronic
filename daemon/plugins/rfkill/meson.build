install_data(
  '61-gnome-settings-daemon-rfkill.rules',
  install_dir: join_paths(udev_dir, 'rules.d')
)

sources = files(
  'gsd-rfkill-manager.c',
  'rfkill-glib.c'
)

deps = plugins_deps
deps += [
  gio_unix_dep,
  gudev_dep,
  m_dep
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
