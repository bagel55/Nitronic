dbus_service_inc = include_directories('..', '../..')

libnitronic_service = static_library('nitronic-service',
  'nitronic-service.c',
  dependencies: [gio_dep],
  include_directories: dbus_service_inc,
)

executable('nitronic-shell-notifications-service',
  'nitronic-shell-notifications-service.c',
  dbus_interface_header.process(shell_ifaces / 'org.freedesktop.Notifications.xml'),
  dependencies: [gio_dep],
  link_with: libnitronic_service,
  include_directories: dbus_service_inc,
  c_args: ['-DG_LOG_DOMAIN="ShellNotificationsService"'],
  install_dir: libexecdir,
  install: true,
)

executable('nitronic-shell-screencast-service',
  'nitronic-shell-screencast-service.c',
  dbus_interface_header.process(shell_ifaces / 'io.github.bagel55.Nitronic.Shell.Screencast.xml'),
  '../shell-screencast-error.c',
  dependencies: [gio_dep, gtk_dep, json_glib_dep,
                 gstreamer_dep],
  link_with: libnitronic_service,
  include_directories: dbus_service_inc,
  c_args: ['-DG_LOG_DOMAIN="ShellScreencastService"',
           '-DLOCALEDIR="@0@"'.format(localedir)],
  install_dir: libexecdir,
  install: true,
)

executable('nitronic-shell-screensaver-service',
  'nitronic-shell-screensaver-service.c',
  dbus_interface_header.process(nitronic_dbus_interfaces_dir / 'org.gnome.ScreenSaver.xml'),
  dependencies: [gio_dep],
  link_with: libnitronic_service,
  include_directories: dbus_service_inc,
  c_args: ['-DG_LOG_DOMAIN="ShellScreenSaverService"'],
  install_dir: libexecdir,
  install: true,
)

foreach service, binary : {
  'io.github.bagel55.Nitronic.Shell.Notifications': 'nitronic-shell-notifications-service',
  'io.github.bagel55.Nitronic.Shell.Screencast': 'nitronic-shell-screencast-service',
  'org.gnome.ScreenSaver': 'nitronic-shell-screensaver-service',
}
  service_conf = configuration_data()
  service_conf.set('service', service)
  service_conf.set('libexecdir', libexecdir)
  service_conf.set('binary', binary)
  configure_file(
    input: 'dbus-service.service.in',
    output: service + '.service',
    configuration: service_conf,
    install_dir: servicedir,
  )
endforeach
