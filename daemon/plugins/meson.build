all_plugins = [
    ['a11y-settings', 'A11ySettings', 'GNOME accessibility'],
    ['color', 'Color', 'GNOME color management'],
    ['datetime', 'Datetime', 'GNOME date & time'],
    ['power', 'Power', 'GNOME power management'],
    ['housekeeping', 'Housekeeping', 'GNOME maintenance of expirable data'],
    ['keyboard', 'Keyboard', 'GNOME keyboard configuration'],
    ['media-keys', 'MediaKeys', 'GNOME keyboard shortcuts'],
    ['screensaver-proxy', 'ScreensaverProxy', 'GNOME FreeDesktop screensaver'],
    ['sharing', 'Sharing', 'GNOME file sharing'],
    ['sound', 'Sound', 'GNOME sound sample caching'],
    ['usb-protection', 'UsbProtection', 'GNOME USB protection'],
    ['xsettings', 'XSettings', 'GNOME XSettings'],
    ['smartcard', 'Smartcard', 'GNOME smartcard'],
    ['print-notifications', 'PrintNotifications', 'GNOME printer notifications'],
    ['rfkill', 'Rfkill', 'GNOME RFKill support'],
    ['wwan', 'Wwan', 'GNOME WWan support'],
]

disabled_plugins = []

if not enable_xsettings
    disabled_plugins += ['xsettings']
endif

gnome_session_ctl = get_option('gnome_session_ctl_path')
if gnome_session_ctl == ''
  gnome_session_ctl = join_paths(gsd_libexecdir, 'nitronic-session-ctl')
endif

if not enable_smartcard
    disabled_plugins += ['smartcard']
endif

if not enable_usb_protection
    disabled_plugins += ['usb-protection']
endif

if not enable_cups
    disabled_plugins += ['cups']
endif

if not enable_rfkill
    disabled_plugins += ['rfkill']
endif

if not enable_wwan
    disabled_plugins += ['wwan']
endif

if not enable_colord
  disabled_plugins += ['color']
endif

if not enable_cups
  disabled_plugins += ['print-notifications']
endif

# Specify futher required units, 'before' or 'after' may be specified if ordering is needed
plugin_gate_units = {
    'xsettings': [
      # Both after/before. after for stopping reliably, before for synchronisation
      ['nitronic-session-x11-services.target', 'after'],
      ['nitronic-session-x11-services-ready.target', 'before'],
    ],
#    'smartcard': [['smartcard.target']],
}

plugins_conf = configuration_data()
plugins_conf.set('libexecdir', gsd_libexecdir)

plugins_deps = [libgsd_dep, libcanberra_dep]

plugins_cflags = ['-DGNOME_SETTINGS_LOCALEDIR="@0@"'.format(gsd_localedir)]

all_plugins_file = []

cflags = [
    '-DG_LOG_DOMAIN="common"'
] + plugins_cflags
plugin_name = 'common'
subdir('common')
plugins_deps += gsdapp_dep

# Plugins that run together in the single nitronic-daemon process. The others are
# separate processes: smartcard, print-notifications and wwan are only needed with that
# hardware, and xsettings only for X11 sessions.
daemon_plugins = [
    'a11y-settings', 'color', 'datetime', 'power', 'housekeeping', 'keyboard',
    'media-keys', 'screensaver-proxy', 'sharing', 'sound', 'usb-protection', 'rfkill',
]
merged_plugins = []
# not started on the login screen (they used to run only in user sessions)
user_session_plugins = ['color', 'datetime', 'housekeeping', 'screensaver-proxy', 'sound']

foreach plugin: all_plugins
    plugin_name = plugin[0]
    plugin_name_case = plugin[1]
    plugin_description = plugin[2]
    plugin_dbus_name='io.github.bagel55.Nitronic.Daemon.@0@'.format(plugin_name_case)

    cflags = [
        '-DG_LOG_DOMAIN="@0@-plugin"'.format(plugin_name),
        '-DPLUGIN_NAME="@0@"'.format(plugin_name),
        '-DPLUGIN_DBUS_NAME="@0@"'.format(plugin_dbus_name),
    ] + plugins_cflags

    if not disabled_plugins.contains(plugin_name) and daemon_plugins.contains(plugin_name)
        subdir(plugin_name)
    elif not disabled_plugins.contains(plugin_name)
        user_target = 'io.github.bagel55.Nitronic.Daemon.@0@.target'.format(plugin_name_case)
        user_service = 'io.github.bagel55.Nitronic.Daemon.@0@.service'.format(plugin_name_case)

        unit_conf = configuration_data()
        unit_conf.set('plugin_name', plugin_name)
        unit_conf.set('description', plugin_description)
        unit_conf.set('libexecdir', gsd_libexecdir)
        unit_conf.set('gnome_session_ctl', gnome_session_ctl)
        unit_conf.set('plugin_dbus_name', plugin_dbus_name)

        gates_all = []
        gates_after = []
        gates_before = []
        foreach gate: plugin_gate_units.get(plugin_name, [])
            gates_all += [gate[0]]
            if gate.length() > 1
                if gate[1] == 'before'
                    gates_before += [gate[0]]
                elif gate[1] == 'after'
                    gates_after += [gate[0]]
                else
                    error('Ordering key must be either "before" or "after"')
                endif
            endif
        endforeach
        gate_unit_section = []
        if gates_all.length() > 0
            gate_unit_section += ['Requisite=' + ' '.join(gates_all)]
            gate_unit_section += ['PartOf=' + ' '.join(gates_all)]

            if gates_after.length() > 0
                gate_unit_section += ['After=' + ' '.join(gates_after)]
            endif
            if gates_before.length() > 0
                gate_unit_section += ['Before=' + ' '.join(gates_before)]
            endif
        endif
        unit_conf.set('plugin_gate_units_section', '\n'.join(gate_unit_section))

        if enable_systemd_units or enable_systemd
            configure_file(
                input: 'gsd.service.in',
                output: user_service,
                configuration: unit_conf,
                install_dir: systemd_userunitdir
            )
            configure_file(
                input: 'gsd.target.in',
                output: user_target,
                configuration: unit_conf,
                install_dir: systemd_userunitdir
            )

            foreach target: gates_all
                meson.add_install_script('meson-add-wants.sh', systemd_userunitdir, target + '.wants/', user_service)
            endforeach
        endif

        subdir(plugin_name)
    endif
endforeach

# The daemon: every plugin in merged_plugins, one process (nitronic-daemon.c)
plugin_entries = []
daemon_deps = []
foreach plugin: merged_plugins
    case = ''
    foreach info: all_plugins
        if info[0] == plugin['name']
            case = info[1]
        endif
    endforeach
    plugin_entries += ['PLUGIN ("@0@", "io.github.bagel55.Nitronic.Daemon.@1@", gsd_@2@_manager_get_type, @3@)'.format(
        plugin['name'], case, plugin['name'].underscorify(),
        user_session_plugins.contains(plugin['name']) ? 'TRUE' : 'FALSE')]
    daemon_deps += declare_dependency(link_whole: plugin['lib'], dependencies: plugin['deps'])
endforeach

daemon_plugins_conf = configuration_data()
daemon_plugins_conf.set('PLUGINS', ' \\\n    '.join(plugin_entries))
daemon_plugins_h = configure_file(
    output: 'nitronic-daemon-plugins.h',
    configuration: daemon_plugins_conf,
    input: 'nitronic-daemon-plugins.h.in',
)

executable(
    'nitronic-daemon',
    ['nitronic-daemon.c', daemon_plugins_h],
    include_directories: [top_inc, common_inc],
    dependencies: daemon_deps + plugins_deps + [gio_unix_dep],
    c_args: ['-DG_LOG_DOMAIN="nitronic-daemon"'] + plugins_cflags,
    install: true,
    install_rpath: gsd_pkglibdir,
    install_dir: gsd_libexecdir,
)

daemon_unit_conf = configuration_data()
daemon_unit_conf.set('libexecdir', gsd_libexecdir)
daemon_unit_conf.set('gnome_session_ctl', gnome_session_ctl)

if enable_systemd_units or enable_systemd
    configure_file(
        input: 'nitronic-daemon.service.in',
        output: 'nitronic-daemon.service',
        configuration: daemon_unit_conf,
        install_dir: systemd_userunitdir,
    )
endif
