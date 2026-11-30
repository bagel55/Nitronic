executable('nitronic-shell-screensaver-service',
  'nitronic-shell-screensaver-service.c',
  dependencies: [gio_dep],
  include_directories: include_directories('..', '../..'),
  c_args: ['-DG_LOG_DOMAIN="ShellScreenSaverService"'],
  install_dir: libexecdir,
  install: true,
)

configure_file(
  input: 'org.gnome.ScreenSaver.service.in',
  output: 'org.gnome.ScreenSaver.service',
  configuration: service_data,
  install_dir: servicedir,
)
