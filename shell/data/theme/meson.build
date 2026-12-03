theme_sources = files([
  'nitronic-shell-high-contrast.scss',
  'nitronic-shell-dark.scss',
  'nitronic-shell-light.scss',
  'nitronic-shell-sass/_colors.scss',
  'nitronic-shell-sass/_common.scss',
  'nitronic-shell-sass/_default-colors.scss',
  'nitronic-shell-sass/_drawing.scss',
  'nitronic-shell-sass/_high-contrast-colors.scss',
  'nitronic-shell-sass/_palette.scss',
  'nitronic-shell-sass/_widgets.scss',
  'nitronic-shell-sass/widgets/_a11y.scss',
  'nitronic-shell-sass/widgets/_app-grid.scss',
  'nitronic-shell-sass/widgets/_base.scss',
  'nitronic-shell-sass/widgets/_blur.scss',
  'nitronic-shell-sass/widgets/_buttons.scss',
  'nitronic-shell-sass/widgets/_calendar.scss',
  'nitronic-shell-sass/widgets/_check-box.scss',
  'nitronic-shell-sass/widgets/_corner-ripple.scss',
  'nitronic-shell-sass/widgets/_dash.scss',
  'nitronic-shell-sass/widgets/_dialogs.scss',
  'nitronic-shell-sass/widgets/_entries.scss',
  'nitronic-shell-sass/widgets/_ibus-popup.scss',
  'nitronic-shell-sass/widgets/_keyboard.scss',
  'nitronic-shell-sass/widgets/_login-lock.scss',
  'nitronic-shell-sass/widgets/_message-list.scss',
  'nitronic-shell-sass/widgets/_misc.scss',
  'nitronic-shell-sass/widgets/_notifications.scss',
  'nitronic-shell-sass/widgets/_osd.scss',
  'nitronic-shell-sass/widgets/_overview.scss',
  'nitronic-shell-sass/widgets/_panel.scss',
  'nitronic-shell-sass/widgets/_popovers.scss',
  'nitronic-shell-sass/widgets/_qr-code.scss',
  'nitronic-shell-sass/widgets/_quick-settings.scss',
  'nitronic-shell-sass/widgets/_screenshot.scss',
  'nitronic-shell-sass/widgets/_scrollbars.scss',
  'nitronic-shell-sass/widgets/_search-entry.scss',
  'nitronic-shell-sass/widgets/_search-results.scss',
  'nitronic-shell-sass/widgets/_slider.scss',
  'nitronic-shell-sass/widgets/_switcher-popup.scss',
  'nitronic-shell-sass/widgets/_switches.scss',
  'nitronic-shell-sass/widgets/_tiling.scss',
  'nitronic-shell-sass/widgets/_tray.scss',
  'nitronic-shell-sass/widgets/_window-picker.scss',
  'nitronic-shell-sass/widgets/_workspace-switcher.scss',
  'nitronic-shell-sass/widgets/_workspace-thumbnails.scss'
])

# Always generated from the SCSS, so every variant (high contrast too)
# follows the source; the theme resource keeps GNOME's file names
# (nitronic-shell-theme.gresource.xml)
sassc = find_program('sassc')
foreach variant : ['high-contrast', 'dark', 'light']
  theme_deps += custom_target('nitronic-shell-@0@.css'.format(variant),
                              input: 'nitronic-shell-@0@.scss'.format(variant),
                              output: 'nitronic-shell-@0@.css'.format(variant),
                              command: [sassc, '-a', '@INPUT@', '@OUTPUT@'],
                              depend_files: theme_sources)
endforeach
