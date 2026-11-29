sources = files(
  'bus-watch-namespace.c',
  'gsd-media-keys-manager.c',
  'mpris-controller.c'
)


marshal = 'gsd-marshal'

sources += gnome.genmarshal(
  marshal,
  sources: marshal + '.list',
  prefix: marshal.underscorify(),
  internal: true
)

sources += gnome.gdbus_codegen(
  'shell-key-grabber',
  'org.gnome.ShellKeyGrabber.xml',
  interface_prefix: 'org.gnome.',
  namespace: 'Shell'
)

deps = plugins_deps + [
  gio_unix_dep,
  gsd_enums_dep,
  gsettings_desktop_dep,
  libcommon_dep,
  gnome_desktop_dep,
  libgvc_dep,
  libpulse_mainloop_glib_dep,
  m_dep,
  upower_glib_dep
]

if enable_gudev
  deps += gudev_dep
endif


# Part of the single nitronic-daemon process (plugins/meson.build)
plugin_lib = static_library(
  'nitronic-daemon-' + plugin_name + '-plugin',
  sources,
  include_directories: top_inc,
  dependencies: deps,
  c_args: cflags,
)
merged_plugins += {'name': plugin_name, 'lib': plugin_lib, 'deps': deps}

# Standalone binary of just this plugin, built only for its tests
executable(
  'nitronic-daemon-' + plugin_name,
  [files('main.c'), main_helper_sources],
  include_directories: top_inc,
  dependencies: deps,
  c_args: cflags,
  link_whole: plugin_lib,
  build_by_default: false,
)
