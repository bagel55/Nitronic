project(
  'nitronic-settings-backend', 'c',
  version: '1.0',
  license: 'GPL2+',
  default_options: ['buildtype=debugoptimized', 'c_std=gnu11', 'warning_level=2'],
  meson_version: '>= 0.60.0'
)

gio_dep = dependency('gio-2.0', version: '>= 2.82.0')
dconf_dep = dependency('dconf', version: '>= 0.40')

shared_module(
  'nitronicsettings',
  'nitronic-settings-backend.c',
  dependencies: [gio_dep, dconf_dep],
  c_args: ['-Wno-unused-parameter'],
  install: true,
  install_dir: get_option('libdir') / 'gio' / 'modules',
)
