calendar_sources = [
  dbus_interface_header.process(shell_ifaces / 'io.github.bagel55.Nitronic.Shell.CalendarServer.xml'),
  'nitronic-shell-calendar-server.c',
  'nitronic-shell-calendar-server.h',
  'calendar-sources.c',
  'calendar-sources.h',
  'reminder-launch-context.c',
  'reminder-launch-context.h',
  'reminder-watcher.c',
  'reminder-watcher.h'
]

calendar_server = executable('nitronic-shell-calendar-server', calendar_sources,
  dependencies: [ecal_dep, eds_dep, gio_dep],
  include_directories: include_directories('..', '../..'),
  c_args: [
    '-DPREFIX="@0@"'.format(prefix),
    '-DLIBDIR="@0@"'.format(libdir),
    '-DDATADIR="@0@"'.format(datadir),
    '-DG_LOG_DOMAIN="ShellCalendarServer"'
  ],
  install_dir: libexecdir,
  install: true
)

service_file = 'io.github.bagel55.Nitronic.Shell.CalendarServer.service'

configure_file(
  input: service_file + '.in',
  output: service_file,
  configuration: service_data,
  install_dir: servicedir
)
