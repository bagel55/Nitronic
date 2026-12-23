# Shared tests dependencies.
tests_dependencies = [
  compiled_schemas,
  data_resources_targets,
]

# C unit tests
c_unit_tests = {
  'app-usage': {},
  'break-manager': {},
  # Needs shared-mime-info on XDG_DATA_DIRS (the unit-tests check adds it)
  'mime-sniffer': {},
  'util': {},
  'window-layout': {},
  'time-limits-manager': {
    # The tests write their times in UTC
    'env': { 'TZ': 'UTC' },
  },
}

foreach test, extra_args : c_unit_tests
  test(test,
    executable(test + '-test', 'unit-c/@0@.c'.format(test),
      include_directories: [conf_inc, include_directories('../src')],
      dependencies: [libshell_dep, mutter_dep, gio_dep, json_glib_dep, pango_dep],
    ),
    suite: 'unit',
    depends: tests_dependencies,
    protocol: 'tap',
    args: ['--tap'],
    env: extra_args.get('env', {}),
  )
endforeach
