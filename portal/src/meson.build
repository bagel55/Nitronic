gnome = import('gnome')
pkg = import('pkgconfig')

xdg_desktop_portal_dep = dependency('xdg-desktop-portal', version: '>= 1.21.1')

# Desktop Portal D-Bus interfaces
desktop_portal_dbus_interfaces = nitronic_portal_interfaces + [
  'org.freedesktop.impl.portal.Request',
  'org.freedesktop.impl.portal.Session',
]

desktop_portal_interfaces_dir = xdg_desktop_portal_dep.get_variable(
  pkgconfig: 'interfaces_dir')

desktop_portal_dbus_interfaces_files = []
foreach intf: desktop_portal_dbus_interfaces
  desktop_portal_dbus_interfaces_files += [desktop_portal_interfaces_dir / '@0@.xml'.format(intf)]
endforeach

built_sources = gnome.gdbus_codegen(
  'xdg-desktop-portal-dbus',
  sources: desktop_portal_dbus_interfaces_files,
  interface_prefix: 'org.freedesktop.impl.portal.',
  namespace: 'XdpImpl',
)

# Nitronic D-Bus interfaces (shared ones from libnitronic)
top_srcdir = meson.project_source_root()
nitronic_dbus_interfaces_dir = dependency('libnitronic').get_variable('dbusinterfacesdir')
shell_dbus_interfaces = files(
  top_srcdir / 'data' / 'org.freedesktop.Accounts.User.xml',
  top_srcdir / 'data' / 'org.freedesktop.Accounts.xml',
  nitronic_dbus_interfaces_dir / 'io.github.bagel55.Nitronic.Compositor.Clipboard.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Mutter.DisplayConfig.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Mutter.InputCapture.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Mutter.RemoteDesktop.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Mutter.ScreenCast.xml',
  nitronic_dbus_interfaces_dir / 'io.github.bagel55.Nitronic.Shell.Introspect.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Shell.Screenshot.xml',
  nitronic_dbus_interfaces_dir / 'org.gtk.Notifications.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.Shell.xml',
  nitronic_dbus_interfaces_dir / 'io.github.bagel55.Nitronic.Settings.GlobalShortcutsProvider.xml',
  nitronic_dbus_interfaces_dir / 'org.gnome.GlobalShortcutsRebind.xml',
)

built_sources += gnome.gdbus_codegen(
  'shell-dbus',
  sources: shell_dbus_interfaces,
  interface_prefix: 'org.freedesktop.impl.portal.',
  annotations: [
    ['io.github.bagel55.Nitronic.Compositor.Clipboard', 'org.gtk.GDBus.C.Name', 'OrgGnomeMutterClipboard'],
    ['io.github.bagel55.Nitronic.Shell.Introspect', 'org.gtk.GDBus.C.Name', 'OrgGnomeShellIntrospect'],
    ['io.github.bagel55.Nitronic.Settings.GlobalShortcutsProvider', 'org.gtk.GDBus.C.Name', 'OrgGnomeSettingsGlobalShortcutsProvider'],
  ],
)

# GResources
built_sources += gnome.compile_resources(
  'xdg-desktop-portal-nitronic-resources',
  'xdg-desktop-portal-nitronic.gresource.xml',
  c_name: '_xdg_desktop',
)

# config.h
config_h = configuration_data()
config_h.set_quoted('GETTEXT_PACKAGE', meson.project_name())
config_h.set_quoted('LOCALEDIR', prefix / get_option('localedir'))
config_h.set_quoted('PACKAGE_NAME', meson.project_name())
config_h.set_quoted('PACKAGE_STRING', '@0@ @1@'.format(meson.project_name(), meson.project_version()))
built_sources += configure_file(output: 'config.h', configuration: config_h)

# Sources
adw_min_version = '>= 1.7.alpha'

libadwaita_dep = dependency(
  'libadwaita-1',
  version: adw_min_version,
  default_options: [
    'examples=false',
    'introspection=disabled',
    'tests=false',
    'vapi=false',
  ],
)
deps = [
  declare_dependency(sources: built_sources),
  meson.get_compiler('c').find_library('m'),
  dependency('fontconfig'),
  dependency('glib-2.0', version: '>= 2.76'),
  dependency('gio-unix-2.0'),
  dependency('gtk4', version: '>= 4.0'),
  dependency('gtk4-unix-print', version: '>= 4.0'),
  dependency('gsettings-desktop-schemas', version: '>= 47.alpha'),
  dependency('gnome-desktop-4'),
  dependency('gnome-bg-4'),
  dependency('libgxdp'),
  libadwaita_dep,
  xdg_desktop_portal_dep,
]

sources = built_sources + files(
  'access.c',
  'account.c',
  'accountdialog.c',
  'appchooser.c',
  'appchooserrow.c',
  'appchooserdialog.c',
  'background.c',
  'clipboard.c',
  'displaystatetracker.c',
  'dynamic-launcher.c',
  'fc-monitor.c',
  'filechooser.c',
  'inputcapture.c',
  'inputcapturedialog.c',
  'globalshortcuts.c',
  'gnomeinputcapture.c',
  'gnomescreencast.c',
  'lockdown.c',
  'notification.c',
  'print.c',
  'remotedesktop.c',
  'remotedesktopdialog.c',
  'request.c',
  'screenshot.c',
  'screenshotdialog.c',
  'screencast.c',
  'screencastgeometrycontainer.c',
  'screencastwidget.c',
  'screencastdialog.c',
  'session.c',
  'settings.c',
  'shellintrospect.c',
  'usbdialog.c',
  'usb.c',
  'utils.c',
  'wallpaperdialog.c',
  'wallpaperpreview.c',
  'wallpaper.c',
  'xdg-desktop-portal-nitronic.c',
)

common_flags = []

add_project_arguments(common_flags, language: 'c')

executable(
  'xdg-desktop-portal-nitronic',
  sources,
  dependencies: deps,
  install: true,
  install_dir: libexecdir,
)

install_data (
  'xdg-desktop-portal-nitronic.gschema.xml',
  install_dir : datadir / 'glib-2.0' / 'schemas',
)

gnome.post_install(glib_compile_schemas: true)
