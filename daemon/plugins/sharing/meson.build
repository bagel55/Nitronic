sources = files(
  'gsd-sharing-manager.c'
)

deps = plugins_deps + [
  gio_unix_dep,
  libnotify_dep,
]

if enable_systemd
  deps += libsystemd_dep
elif enable_elogind
  deps += elogind_dep
endif

if enable_network_manager
  deps += libnm_dep
endif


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
