helpers_cdata = configuration_data()
helpers_cdata.set('libexecdir', libexecdir)

# backlight helper
configure_file(
  input: 'io.github.bagel55.nitronic.compositor.backlight-helper.policy.in',
  output: 'io.github.bagel55.nitronic.compositor.backlight-helper.policy',
  configuration: helpers_cdata,
  install_dir: join_paths(datadir, 'polkit-1', 'actions')
)

executable('nitronic-compositor-backlight-helper',
  sources: [
    files('meta-backlight-helper.c'),
  ],
  include_directories: top_includepath,
  install_rpath: pkglibdir,
  install_dir: libexecdir,
  install: true,
)
