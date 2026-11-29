project(
  'libnitronic',
  version: '0.1.0',
  license: 'GPL2+',
  meson_version: '>= 0.60.0'
)

# D-Bus interfaces that more than one component uses, defined once here. Components
# generate their own code from them (gdbus-codegen, or the shell's resources) and find
# them through libnitronic.pc:
#   dependency('libnitronic').get_variable('dbusinterfacesdir')
interfacesdir = get_option('datadir') / 'nitronic' / 'dbus-interfaces'
install_subdir('dbus-interfaces', install_dir: interfacesdir, strip_directory: true)

import('pkgconfig').generate(
  name: 'libnitronic',
  description: 'Nitronic shared definitions',
  dataonly: true,
  variables: ['dbusinterfacesdir=${prefix}' / interfacesdir],
)
