# Install the .desktop file that tells GDM about the GNOME session

i18n.merge_file(
  type: 'desktop',
  input: configure_file(
    input: 'nitronic.desktop.in.in',
    output: '@BASENAME@',
    configuration: {
      'bindir': session_bindir,
    },
  ),
  output: '@BASENAME@',
  po_dir: po_dir,
  install: true,
  install_dir: session_datadir / 'wayland-sessions',
)

# Next, let's install the necessary systemd scaffolding

install_data(
    'nitronic.session.conf',
    install_dir: systemd_userunitdir / 'nitronic-session@nitronic.target.d',
)

systemd_service = [
  'nitronic-session-manager@.service',
  'nitronic-session-signal-init.service',
  'nitronic-session-restart-dbus.service',
  'nitronic-session-monitor.service',
]

foreach service: systemd_service
  configure_file(
    input: service + '.in',
    output: service,
    install: true,
    install_dir: systemd_userunitdir,
    configuration: {
      'libexecdir': session_libexecdir,
    },
  )
endforeach

systemd_target = [
  'nitronic-session@.target',
  'nitronic-session.target',
  'nitronic-session-basic-services.target',
  'nitronic-session-services.target',
  'nitronic-session-pre.target',
  'nitronic-session-manager.target',
  'nitronic-session-initialized.target',
  'nitronic-session-shutdown.target',
  'nitronic-session-x11-services.target',
  'nitronic-session-x11-services-ready.target',
]

install_data(
  systemd_target,
  install_dir: systemd_userunitdir
)

# Install resource limits that are applied to GNOME-launched apps

install_data(
  'app-override.scope.conf',
  rename: 'override.conf',
  install_dir : join_paths(systemd_userunitdir, 'app-gnome-.scope.d')
)

# FIXME: https://github.com/systemd/systemd/issues/37104
install_data(
  'app-override.scope.conf',
  rename: 'override.conf',
  install_dir : join_paths(systemd_userunitdir, 'app-flatpak-.scope.d')
)

# Install some other misc. configuration files

i18n.merge_file(
  type: 'desktop',
  input: 'nitronic.session.desktop',
  output: 'nitronic.session',
  po_dir: po_dir,
  install: true,
  install_dir: join_paths(session_pkgdatadir, 'sessions')
)

install_data(
  'io.github.bagel55.Nitronic.Session.gschema.xml',
  install_dir: join_paths(session_datadir, 'glib-2.0', 'schemas'),
)

install_data(
  'nitronic-portals.conf',
  install_dir: session_datadir / 'xdg-desktop-portal',
)

if get_option('mimeapps')
  install_data(
    'nitronic-mimeapps.list',
    install_dir: session_datadir / 'applications',
  )
endif
