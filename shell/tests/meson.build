# Shared tests dependencies.
tests_dependencies = [
  compiled_schemas,
  data_resources_targets,
]

# C unit tests
c_unit_tests = {
  'break-manager': {},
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

# The automation suite runs the shell headless on mutter's test library
# (shell/meson.build says when it's missing).
if have_xwayland and mutter_test_dep.found()
  mutter_tests_datadir = mutter_test_dep.get_variable('tests_datadir')
  dbusrunnerconf = configuration_data()
  dbusrunnerconf.set('MUTTER_TEST_PKGDATADIR', mutter_tests_datadir)
  dbusrunnerconf.set('SRCDIR', meson.current_source_dir())

  dbus_runner = configure_file(
    input: 'gnome-shell-dbus-runner.py.in',
    output: 'gnome-shell-dbus-runner.py',
    configuration: dbusrunnerconf,
  )

  shell_tests = [
    {
      'name': 'minimal',
    },
    {
      'name': 'basic',
    },
    {
      'name': 'closeWithActiveWindows',
      'env': {
        # The shader cache used by the clients can cause writes to the test home
        # directory during its removal by nitronic-shell-test-tool
        'MESA_SHADER_CACHE_DISABLE': '1',
      },
    },
    {
      'name': 'multiMonitor',
    },
    {
      'name': 'uiGroupSize',
    },
    {
      'name': 'headlessStart',
      'options': ['--hotplug'],
    },
    {
      'name': 'fittsy',
    },
    {
      'name': 'easeReplace',
    },
    {
      'name': 'tour',
    },
    {
      'name': 'loginReauth',
    },
    {
      'name': 'fadeInterrupt',
    },
    {
      'name': 'lifetimes',
    },
    {
      'name': 'completions',
    },
    {
      'name': 'chrome',
    },
  ]

  libgvc_path = fs.parent(libgvc.get_variable('libgvc').full_path())

  # The shell tests are modules the shell loads with --automation-module; core
  # and hwtest are performance tests for nitronic-shell-test-tool.
  test_module_names = []
  foreach shell_test : shell_tests
    test_module_names += shell_test['name']
  endforeach
  test_modules = {}
  foreach name : test_module_names + ['core', 'hwtest']
    test_modules += {
      name: shared_module(name, 'shell/@0@.c'.format(name),
        include_directories: [conf_inc, include_directories('../src')],
        dependencies: [libshell_dep, mutter_dep, mutter_test_dep, gio_dep, json_glib_dep],
        name_prefix: '',
      ),
    }
  endforeach

  background_file = join_paths(meson.current_source_dir(), 'data', 'background.png')

  shell_testenv = environment()
  shell_testenv.set('G_DEBUG', 'fatal-warnings')
  shell_testenv.set('G_MESSAGES_DEBUG', 'nitronic-shell')
  shell_testenv.set('NITRONIC_SHELL_DATADIR', data_builddir)
  shell_testenv.set('NITRONIC_SHELL_BUILDDIR', src_builddir)
  shell_testenv.set('GNOME_SHELL_SESSION_MODE', 'user')
  shell_testenv.set('SHELL_BACKGROUND_IMAGE', '@0@'.format(background_file))
  shell_testenv.append('LD_LIBRARY_PATH', libgvc_path, separator: ':')

  foreach shell_test : shell_tests
    test_name = shell_test['name']
    options = shell_test.get('options', [])

    local_test_env = shell_testenv
    foreach var, value : shell_test.get('env', {})
      local_test_env.set(var, value)
    endforeach

    test(test_name, dbus_runner,
      suite: 'shell',
      args: [
        test_tool,
        '--headless',
        options,
        test_modules[test_name].full_path(),
      ],
      depends: [
        gnome_shell_binary,
        gnome_shell_perf_helper,
        test_modules[test_name],
        tests_dependencies,
      ],
      env: local_test_env,
    )
  endforeach
endif
