dbus_service_inc = include_directories('..', '../..')

executable('nitronic-shell-notifications-service',
  'nitronic-shell-notifications-service.c',
  dependencies: [gio_dep],
  include_directories: dbus_service_inc,
  c_args: ['-DG_LOG_DOMAIN="ShellNotificationsService"'],
  install_dir: libexecdir,
  install: true,
)

executable('nitronic-shell-screencast-service',
  'nitronic-shell-screencast-service.c',
  dependencies: [gio_dep, gtk_dep, json_glib_dep,
                 gstreamer_dep],
  include_directories: dbus_service_inc,
  c_args: ['-DG_LOG_DOMAIN="ShellScreencastService"',
           '-DLOCALEDIR="@0@"'.format(localedir)],
  install_dir: libexecdir,
  install: true,
)

foreach service, binary : {
  'io.github.bagel55.Nitronic.Shell.Notifications': 'nitronic-shell-notifications-service',
  'io.github.bagel55.Nitronic.Shell.Screencast': 'nitronic-shell-screencast-service',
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
