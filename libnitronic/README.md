# libnitronic

What Nitronic's components share, defined once.

- `dbus-interfaces/`: every D-Bus interface used by more than one component. The component
  that implements an interface and the ones that call it all build from the file here, so
  they can't drift apart. Interfaces used by a single component stay with it.

Components find these through `libnitronic.pc` (`dbusinterfacesdir`). Per-component C
naming (`org.gtk.GDBus.C.Name` on an interface) is passed in each component's meson
`annotations:`, not written in the shared files.

Planned (ROADMAP.md, phase 1): config access, theme tokens and logging as a C library.
