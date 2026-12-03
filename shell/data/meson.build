data_builddir = meson.current_build_dir()

desktop_files = []
service_files = []

if have_portal_helper
  desktop_files += 'io.github.bagel55.Nitronic.Shell.PortalHelper.desktop'
  service_files += 'io.github.bagel55.Nitronic.Shell.PortalHelper.service'
endif

foreach desktop_file : desktop_files
  i18n.merge_file(
    input: desktop_file + '.in',
    output: desktop_file,
    po_dir: po_dir,
    install: true,
    install_dir: desktopdir,
    type: 'desktop'
  )
endforeach

desktopconf = configuration_data()
desktopconf.set('libexecdir', libexecdir)

i18n.merge_file(
  input: configure_file(
    input: 'io.github.bagel55.Nitronic.Shell.CalendarServer.desktop.in.in',
    output: 'io.github.bagel55.Nitronic.Shell.CalendarServer.desktop.in',
    configuration: desktopconf
  ),
  output: 'io.github.bagel55.Nitronic.Shell.CalendarServer.desktop',
  po_dir: po_dir,
  install: true,
  install_dir: desktopdir,
  type: 'desktop'
)

desktop_directories = [
  'X-GNOME-Shell-Utilities.directory',
  'X-GNOME-Shell-System.directory',
]
foreach desktop_directory : desktop_directories
  i18n.merge_file(
    input: f'@desktop_directory@.desktop.in',
    output: desktop_directory,
    po_dir: po_dir,
    install: true,
    install_dir: join_paths(datadir, 'desktop-directories'),
    type: 'desktop',
  )
endforeach

serviceconf = configuration_data()
serviceconf.set('libexecdir', libexecdir)
foreach service_file : service_files
  configure_file(
    input: service_file + '.in',
    output: service_file,
    configuration: serviceconf,
    install_dir: servicedir
  )
endforeach

theme_deps = []

nitronic_dbus_interfaces_dir = dependency('libnitronic').get_variable('dbusinterfacesdir')
subdir('dbus-interfaces')
subdir('icons')
subdir('theme')

# Compiled into libshell (registered when it loads), so the interfaces the
# shell exports can't go missing the way a separately installed bundle can
dbus_interfaces_resource = gnome.compile_resources(
  'nitronic-shell-dbus-interfaces',
  'nitronic-shell-dbus-interfaces.gresource.xml',
  source_dir: ['dbus-interfaces', nitronic_dbus_interfaces_dir],
  c_name: 'shell_dbus_interfaces'
)

data_resources = [
  {'name': 'icons'},
  {'name': 'osk-layouts'},
  {'name': 'theme', 'deps': theme_deps}
]

install_subdir('sounds', install_dir: pkgdatadir)
data_resources_targets = []
foreach resource : data_resources
  name = resource.get('name')
  deps = resource.get('deps', [])

  data_resources_targets += gnome.compile_resources(
    'nitronic-shell-' + name,
    'nitronic-shell-@0@.gresource.xml'.format(name),
    source_dir: name,
    dependencies: deps,
    gresource_bundle: true,
    install: true,
    install_dir: pkgdatadir
  )
endforeach

cursor_theme_resource = gnome.compile_resources(
  'gnome-shell-cursor-theme',
  'gnome-shell-cursor-theme.gresource.xml',
  source_dir: 'cursor-theme')

perfconf = configuration_data()
perfconf.set('datadir', datadir)
configure_file(
  input: 'perf-background.xml.in',
  output: 'perf-background.xml',
  configuration: perfconf,
  install_dir: pkgdatadir
)

keybinding_files = [
  '50-gnome-shell-launchers.xml',
  '50-gnome-shell-screenshots.xml',
  '50-gnome-shell-system.xml',
]

install_data(keybinding_files, install_dir: keysdir)


schemaconf = configuration_data()
schemaconf.set('GETTEXT_PACKAGE', meson.project_name())
schemaconf.set('DASH_APPS', run_command(
  generate_app_list, 'default-apps/dash.txt',
  check: true,
).stdout())
schemaconf.set('APP_GRID_APPS', run_command(
  generate_app_list, '--pages', 'default-apps/app-grid.txt',
  check: true,
).stdout())
schema = configure_file(
  input: 'io.github.bagel55.Nitronic.Shell.gschema.xml.in',
  output: 'io.github.bagel55.Nitronic.Shell.gschema.xml',
  configuration: schemaconf,
  install_dir: schemadir
)
install_data('00_io.github.bagel55.Nitronic.Shell.gschema.override', install_dir: schemadir)

if have_systemd
  unitconf = configuration_data()
  unitconf.set('bindir', bindir)
  configure_file(
    input: 'org.gnome.Shell@.service.in',
    output: 'org.gnome.Shell@.service',
    configuration: unitconf,
    install_dir: systemduserunitdir
  )
endif

# for unit tests - gnome.compile_schemas() only looks in srcdir
compiled_schemas = custom_target('compile-schemas',
  input: schema,
  output: 'gschemas.compiled',
  command: [find_program('glib-compile-schemas'), '--strict', data_builddir],
)
