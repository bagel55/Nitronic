gschema_config = configuration_data()
gschema_config.set('GETTEXT_DOMAIN', meson.project_name())

message('gschema')
configure_file(
  input: 'io.github.bagel55.Nitronic.Compositor.devkit.gschema.xml.in',
  output: 'io.github.bagel55.Nitronic.Compositor.devkit.gschema.xml',
  configuration: gschema_config,
  install_dir: schemadir,
  install: true,
)
