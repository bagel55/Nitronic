schemas = [
  'io.github.bagel55.Nitronic.Daemon.global-shortcuts.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.peripherals.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.peripherals.wacom.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.color.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.housekeeping.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.media-keys.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.power.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.sharing.gschema.xml',
  'io.github.bagel55.Nitronic.Daemon.plugins.xsettings.gschema.xml'
]

if enable_wwan
  schemas += 'io.github.bagel55.Nitronic.Daemon.plugins.wwan.gschema.xml'
endif

schema_conf = configuration_data()
schema_conf.set('GETTEXT_PACKAGE', meson.project_name())

schemas_xml = []
foreach schema: schemas
  schemas_xml += [configure_file(
    input: schema + '.in',
    output: schema,
    configuration: schema_conf,
    install_dir: gsd_schemadir
  )]
endforeach

enums_header = files('gnome-settings-daemon' / 'gsd-enums.h')

mkenums = gnome.mkenums(
  'io.github.bagel55.Nitronic.Daemon.enums.xml',
  sources: enums_header,
  comments: '<!-- @comment@ -->',
  fhead: '<schemalist>',
  vhead: '  <@type@ id="io.github.bagel55.Nitronic.Daemon.@EnumName@">',
  vprod: '    <value nick="@valuenick@" value="@valuenum@"/>',
  vtail: '  </@type@>',
  ftail: '</schemalist>',
  install_header: true,
  install_dir: gsd_schemadir
)

install_data(
  enums_header,
  install_dir: join_paths(gsd_pkgincludedir, meson.project_name())
)

install_data(
  'gnome-settings-daemon.convert',
  install_dir: join_paths(gsd_datadir, 'GConf', 'gsettings')
)

pkg.generate(
  version: gsd_version,
  name: meson.project_name(),
  description: meson.project_name() + ' specific enumerations',
  filebase: meson.project_name(),
  subdirs: gsd_api_name
)

gsd_enums_dep = declare_dependency(
  include_directories: include_directories('.')
)

meson.override_dependency(meson.project_name(), gsd_enums_dep)

# for unit tests - gnome.compile_schemas() only looks in srcdir
compiled_schemas = custom_target('compile-schemas',
  input: schemas_xml,
  depends: mkenums,
  output: 'gschemas.compiled',
  command: [find_program('glib-compile-schemas'), meson.current_build_dir()],
)
