hotplug_sources = [
  'hotplug-mimetypes.h',
  'shell-mime-sniffer.h',
  'shell-mime-sniffer.c',
  'hotplug-sniffer.c',
  dbus_interface_header.process(shell_ifaces / 'io.github.bagel55.Nitronic.Shell.HotplugSniffer.xml'),
]

executable('nitronic-shell-hotplug-sniffer', hotplug_sources,
  dependencies: [gio_dep, gdk_pixbuf_dep],
  include_directories: include_directories('../..'),
  c_args: '-DG_LOG_DOMAIN="nitronic-shell-hotplug-sniffer"',
  install_dir: libexecdir,
  install: true
)

service_file = 'io.github.bagel55.Nitronic.Shell.HotplugSniffer.service'

configure_file(
  input: service_file + '.in',
  output: service_file,
  configuration: service_data,
  install_dir: servicedir
)
