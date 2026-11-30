src_builddir = meson.current_build_dir()

service_data = configuration_data()
service_data.set('libexecdir', libexecdir)

introspection_common = {
  'install_gir': false,
  'install_typelib': true,
  'install_dir_typelib': pkglibdir,
  'fatal_warnings': get_option('werror'),
}

subdir('calendar-server')
subdir('hotplug-sniffer')
subdir('screensaver-service')
subdir('st')
if have_xwayland
  subdir('tray')
endif

script_data = configuration_data()
script_data.set('bindir', bindir)
script_data.set('datadir', datadir)
script_data.set('libdir', libdir)
script_data.set('libexecdir', libexecdir)
script_data.set('pkgdatadir', pkgdatadir)
script_data.set('pkglibdir', pkglibdir)
script_data.set('PYTHON', python.full_path())
script_data.set('VERSION', meson.project_version())

test_tool = configure_file(
  input: 'nitronic-shell-test-tool.in',
  output: 'nitronic-shell-test-tool',
  configuration: script_data,
  install_dir: bindir
)

typelib_cflags = [
  '-DMUTTER_TYPELIB_DIR="@0@"'.format(mutter_typelibdir),
  '-DSHELL_TYPELIB_DIR="@0@"'.format(pkglibdir),
]

gnome_shell_cflags = [
  '-DCLUTTER_ENABLE_EXPERIMENTAL_API',
  '-DCOGL_ENABLE_EXPERIMENTAL_API',
  '-DVERSION="@0@"'.format(meson.project_version()),
  '-DLOCALEDIR="@0@"'.format(localedir),
  '-DDATADIR="@0@"'.format(datadir),
  '-DGNOME_SHELL_LIBEXECDIR="@0@"'.format(libexecdir),
  '-DNITRONIC_SHELL_DATADIR="@0@"'.format(pkgdatadir),
  '-DGNOME_SHELL_PKGLIBDIR="@0@"'.format(pkglibdir)
]

install_rpath = ':'.join([mutter_typelibdir, pkglibdir])

gnome_shell_deps = [
  gio_unix_dep,
  libxml_dep,
  atk_bridge_dep,
  atspi_dep,
  json_glib_dep,
  gdk_pixbuf_dep,
  gjs_dep,
  mtk_dep,
  clutter_dep,
  gi_dep,
  polkit_dep,
  accountsservice_dep,
  gdm_dep,
  gcr_dep,
  libsystemd_dep,
  libpipewire_dep,
  pango_dep,
  gweather_dep,
  geoclue_dep,
  schemas_dep,
  rsvg_dep,
  ibus_dep,
  glycin_dep,
  gnome_bg_dep,
  gudev_dep,
  gnome_qr_dep,
  malcontent_dep,
]

if have_xwayland
  gnome_shell_deps += x11_dep
endif

gnome_shell_deps += nm_deps

tools_cflags = '-DLOCALEDIR="@0@"'.format(localedir)
tools_deps = [gio_dep, gjs_dep]

libshell_menu_sources = [
  'gtkactionmuxer.h',
  'gtkactionmuxer.c',
  'gtkactionobservable.h',
  'gtkactionobservable.c',
  'gtkactionobserver.h',
  'gtkactionobserver.c'
]

libshell_menu = library('nitronic-shell-menu',
  sources: libshell_menu_sources,
  dependencies: [gio_dep, clutter_dep, mtk_dep],
  include_directories: conf_inc,
  build_rpath: mutter_typelibdir,
  install_rpath: mutter_typelibdir,
  install_dir: pkglibdir,
  install: true
)

libshell_menu_dep = declare_dependency(link_with: libshell_menu)

libshell_public_headers = [
  'shell-app.h',
  'shell-app-system.h',
  'shell-app-usage.h',
  'shell-bar-level.h',
  'shell-blur-effect.h',
  'shell-blur-manager.h',
  'shell-panel-indicators.h',
  'shell-location.h',
  'shell-background-apps.h',
  'shell-break-dispatcher.h',
  'shell-break-manager.h',
  'shell-brightness-manager.h',
  'shell-panel-autohide.h',
  'shell-panel.h',
  'shell-shell-dbus.h',
  'shell-tiling-manager.h',
  'shell-tray-area.h',
  'shell-camera-monitor.h',
  'shell-component-manager.h',
  'shell-edge-drag-gesture.h',
  'shell-entry-menu.h',
  'shell-global.h',
  'shell-invert-lightness-effect.h',
  'shell-action-modes.h',
  'shell-audio-device-selection.h',
  'shell-check-box.h',
  'shell-dialog.h',
  'shell-dnd.h',
  'shell-end-session-dialog.h',
  'shell-keyring-dialog.h',
  'shell-lightbox.h',
  'shell-login-manager.h',
  'shell-modal-dialog.h',
  'shell-monitor-constraint.h',
  'shell-monitor-labeler.h',
  'shell-mount-dialogs.h',
  'shell-box-pointer.h',
  'shell-switch.h',
  'shell-introspect.h',
  'shell-page-indicators.h',
  'shell-focus-caret-tracker.h',
  'shell-spinner.h',
  'shell-locate-pointer.h',
  'shell-pointer-a11y-timeout.h',
  'shell-ripples.h',
  'shell-workspace-switcher-popup.h',
  'shell-mount-operation.h',
  'shell-osd-window-manager.h',
  'shell-panel-button.h',
  'shell-perf-log.h',
  'shell-popup-menu.h',
  'shell-quick-settings.h',
  'shell-screen-shield.h',
  'shell-screen-transition.h',
  'shell-screenshot.h',
  'shell-session-mode.h',
  'shell-permission-dialogs.h',
  'shell-polkit-dialog.h',
  'shell-run-dialog.h',
  'shell-sender-checker.h',
  'shell-slider.h',
  'shell-status-indicators.h',
  'shell-system-actions.h',
  'shell-system-dialogs.h',
  'shell-user-widgets.h',
  'shell-square-bin.h',
  'shell-stack.h',
  'shell-time-change-source.h',
  'shell-time-limits-dispatcher.h',
  'shell-time-limits-manager.h',
  'shell-util.h',
  'shell-volume.h',
  'shell-notification.h',
  'shell-notification-daemon.h',
  'shell-window-attention.h',
  'shell-polkit-agent.h',
  'shell-automount.h',
  'shell-mpris.h',
  'shell-overview.h',
  'shell-parental-controls.h',
  'shell-app-favorites.h',
  'shell-message.h',
  'shell-message-list.h',
  'shell-message-tray.h',
  'shell-magnifier.h',
  'shell-switcher-popup.h',
  'shell-background.h',
  'shell-input-sources.h',
  'shell-keyboard.h',
  'shell-layout-manager.h',
  'shell-pad-osd.h',
  'shell-screenshot-ui.h',
  'shell-swipe-tracker.h',
  'shell-window-manager.h',
  'shell-date-menu.h',
  'shell-thunderbolt.h',
  'shell-bluetooth.h',
  'shell-window-preview.h',
  'shell-window-preview-layout.h',
  'shell-window-tracker.h',
  'shell-workspace.h',
  'shell-workspace-thumbnail.h',
  'shell-workspaces-view.h',
  'shell-wm.h',
  'shell-workspace-background.h'
]

if have_xwayland
  libshell_public_headers += [
    'shell-tray-icon.h',
    'shell-tray-manager.h',
  ]
endif

if have_networkmanager
  libshell_public_headers += 'shell-network-agent.h'
  libshell_public_headers += 'shell-network-dialogs.h'
  libshell_public_headers += 'shell-network.h'
endif

libshell_private_headers = [
  'shell-app-private.h',
  'shell-break-manager-private.h',
  'shell-screen-time-clock.h',
  'shell-time-limits-manager-private.h',
  'shell-app-cache-private.h',
  'shell-app-system-private.h',
  'shell-global-private.h',
  'shell-tray-item-private.h',
  'shell-wm-private.h',
  'shell-calendar-private.h',
  'shell-window-layout-strategy.h',
  'shell-auth-devices.h',
  'shell-auth-prompt.h',
  'shell-batch.h',
  'shell-lock-dialogs.h',
  'shell-user-verifier.h',
  'shell-deferred-work.h',
  'shell-icon-grid.h',
  'shell-app-display.h',
  'shell-app-menu.h',
  'shell-dash.h',
  'shell-search.h',
]

if have_xwayland
  libshell_private_headers += [
    'shell-tray-icon-private.h',
  ]
endif

libshell_sources = [
  'gnome-shell-plugin.c',
  'shell-app.c',
  'shell-app-system.c',
  'shell-app-usage.c',
  'shell-bar-level.c',
  'shell-blur-effect.c',
  'shell-blur-manager.c',
  'shell-panel-indicators.c',
  'shell-location.c',
  'shell-background-apps.c',
  'shell-break-dispatcher.c',
  'shell-break-manager.c',
  'shell-brightness-manager.c',
  'shell-panel-autohide.c',
  'shell-panel.c',
  'shell-shell-dbus.c',
  'shell-tiling-manager.c',
  'shell-tray-area.c',
  'shell-camera-monitor.c',
  'shell-component-manager.c',
  'shell-edge-drag-gesture.c',
  'shell-entry-menu.c',
  'shell-global.c',
  'shell-invert-lightness-effect.c',
  'shell-keyring-prompt.c',
  'shell-keyring-prompt.h',
  'shell-audio-device-selection.c',
  'shell-check-box.c',
  'shell-dialog.c',
  'shell-dnd.c',
  'shell-ease.c',
  'shell-end-session-dialog.c',
  'shell-keyring-dialog.c',
  'shell-lightbox.c',
  'shell-login-manager.c',
  'shell-modal-dialog.c',
  'shell-monitor-constraint.c',
  'shell-monitor-labeler.c',
  'shell-mount-dialogs.c',
  'shell-box-pointer.c',
  'shell-switch.c',
  'shell-introspect.c',
  'shell-page-indicators.c',
  'shell-focus-caret-tracker.c',
  'shell-spinner.c',
  'shell-locate-pointer.c',
  'shell-pointer-a11y-timeout.c',
  'shell-ripples.c',
  'shell-workspace-switcher-popup.c',
  'shell-mount-operation.c',
  'shell-osd-window-manager.c',
  'shell-panel-button.c',
  'shell-perf-log.c',
  'shell-polkit-authentication-agent.c',
  'shell-polkit-authentication-agent.h',
  'shell-popup-menu.c',
  'shell-popup-menu-item.c',
  'shell-popup-menu-manager.c',
  'shell-quick-settings.c',
  'shell-screen-shield.c',
  'shell-screen-transition.c',
  'shell-screenshot.c',
  'shell-session-mode.c',
  'shell-permission-dialogs.c',
  'shell-polkit-dialog.c',
  'shell-run-dialog.c',
  'shell-sender-checker.c',
  'shell-slider.c',
  'shell-status-indicators.c',
  'shell-system-actions.c',
  'shell-system-dialogs.c',
  'shell-user-widgets.c',
  'shell-secure-text-buffer.c',
  'shell-secure-text-buffer.h',
  'shell-square-bin.c',
  'shell-stack.c',
  'shell-screen-time-clock.c',
  'shell-time-change-source.c',
  'shell-time-limits-dispatcher.c',
  'shell-time-limits-manager.c',
  'shell-time-limits-system.c',
  'shell-util.c',
  'shell-volume.c',
  'shell-notification.c',
  'shell-notification-daemon.c',
  'shell-window-attention.c',
  'shell-polkit-agent.c',
  'shell-automount.c',
  'shell-mpris.c',
  'shell-overview.c',
  'shell-overview-controls.c',
  'shell-parental-controls.c',
  'shell-app-favorites.c',
  'shell-message.c',
  'shell-message-list.c',
  'shell-message-tray.c',
  'shell-magnifier.c',
  'shell-switcher-popup.c',
  'shell-background.c',
  'shell-input-sources.c',
  'shell-keyboard.c',
  'shell-layout-manager.c',
  'shell-pad-osd.c',
  'shell-screenshot-ui.c',
  'shell-swipe-tracker.c',
  'shell-window-manager.c',
  'shell-date-menu.c',
  'shell-thunderbolt.c',
  'shell-bluetooth.c',
  'shell-window-preview.c',
  'shell-window-preview-layout.c',
  'shell-window-tracker.c',
  'shell-wm.c',
  'shell-workspace.c',
  'shell-workspace-thumbnail.c',
  'shell-workspaces-view.c',
  'shell-workspace-background.c'
]

if have_xwayland
  libshell_sources += [
    'shell-tray-icon.c',
    'shell-tray-manager.c',
  ]
endif

if have_networkmanager
  libshell_sources += 'shell-network-agent.c'
  libshell_sources += 'shell-network-dialogs.c'
  libshell_sources += 'shell-network.c'
  libshell_sources += 'shell-modem.c'
  libshell_sources += 'shell-modem-private.h'
endif

libshell_private_sources = [
  'shell-app-cache.c',
  'shell-calendar.c',
  'shell-window-layout-strategy.c',
  'shell-tray-item.c',
  'shell-auth-devices.c',
  'shell-auth-prompt.c',
  'shell-auth-widgets.c',
  'shell-batch.c',
  'shell-login-dialog.c',
  'shell-unlock-dialog.c',
  'shell-user-verifier.c',
  'shell-deferred-work.c',
  'shell-icon-grid.c',
  'shell-app-display.c',
  'shell-app-menu.c',
  'shell-dash.c',
  'shell-search.c',
]

libshell_enums = gnome.mkenums_simple('shell-enum-types',
  sources: libshell_public_headers
)

libshell_gir_sources = [
  libshell_enums,
  libshell_public_headers,
  libshell_sources
]

libshell_no_gir_sources = [
  js_resources,
  libshell_private_headers,
  libshell_private_sources
]

dbus_generated = gnome.gdbus_codegen('org-gtk-application',
  'org.gtk.Application.xml',
  namespace: 'Shell'
)

dbus_generated += gnome.gdbus_codegen('switcheroo-control',
  '../data/dbus-interfaces/net.hadess.SwitcherooControl.xml',
  namespace: 'Shell'
)

libshell_no_gir_sources += dbus_generated

libshell_link_with = []
if have_xwayland
  libshell_link_with += [libtray]
endif

libshell = library('shell-' + mutter_api_version,
  sources: libshell_gir_sources + libshell_no_gir_sources,
  dependencies: gnome_shell_deps + [libshell_menu_dep, libst_dep, mutter_dep, gnome_desktop_dep, m_dep, cairo_dep, libgvc_dep],
  include_directories: [conf_inc, include_directories('tray')],
  c_args: gnome_shell_cflags,
  link_with: libshell_link_with,
  build_rpath: mutter_typelibdir,
  install_rpath: install_rpath,
  install_dir: pkglibdir,
  install: true
)

libshell_dep = declare_dependency(
  link_with: libshell,
  dependencies: [libst_dep, mutter_dep],
  include_directories: [include_directories('tray')],
)

libshell_gir_includes = [
  'Clutter-@0@'.format(mutter_api_version),
  'Meta-@0@'.format(mutter_api_version),
  'Gcr-4',
  'GioUnix-2.0',
  'PolkitAgent-1.0',
  'GdkPixbuf-2.0',
  'Atspi-2.0',
  'IBus-1.0'
]

if have_networkmanager
  libshell_gir_includes += ['NM-1.0']
endif

libshell_gir_includes += [
  libgvc_gir[0],
  libst_gir[0]
]

libshell_gir = gnome.generate_gir(libshell,
  sources: libshell_gir_sources,
  nsversion: mutter_api_version,
  namespace: 'Shell',
  includes: libshell_gir_includes,
  extra_args: ['--quiet'],
  kwargs: introspection_common,
)

gnome_shell_binary = executable('nitronic-shell', 'main.c',
  c_args: gnome_shell_cflags + typelib_cflags,
  dependencies: gnome_shell_deps + [libshell_dep, libst_dep, mutter_dep],
  include_directories: [conf_inc],
  build_rpath: mutter_typelibdir,
  install_rpath: install_rpath,
  install: true
)

if have_portal_helper
  executable('nitronic-shell-portal-helper',
    'nitronic-shell-portal-helper.c', portal_resources,
    c_args: tools_cflags,
    dependencies: tools_deps,
    include_directories: [conf_inc],
    install_dir: libexecdir,
    install: true
  )
endif

gnome_shell_perf_helper = executable('nitronic-shell-perf-helper', 'shell-perf-helper.c', js_resources,
  dependencies: [gtk_dep, gio_dep, m_dep],
  include_directories: [conf_inc],
  install_dir: libexecdir,
  install: true
)

run_test = executable('run-js-test', 'run-js-test.c',
  dependencies: [gio_dep, gi_dep, gjs_dep, libshell_dep],
  c_args: typelib_cflags,
  include_directories: [conf_inc],
  build_rpath: mutter_typelibdir,
)
