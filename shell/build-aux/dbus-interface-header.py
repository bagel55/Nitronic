#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Writes a C header holding a D-Bus interface description from
# data/dbus-interfaces as the string `introspection_xml`, so a helper process
# (calendar server, hotplug sniffer, perf and portal helpers, dbus-services)
# exports the very description the shell reads; libshell compiles the same
# files into its resource instead.
#   dbus-interface-header.py INPUT.xml OUTPUT.h
import os
import sys

src, out = sys.argv[1:]
with open(src, encoding='utf-8') as f:
    lines = f.read().splitlines()
body = ''.join('\n  "%s\\n"' % line.replace('\\', '\\\\').replace('"', '\\"')
               for line in lines)
with open(out, 'w', encoding='utf-8') as f:
    f.write('/* Generated from %s by dbus-interface-header.py */\n'
            'static const char introspection_xml[] =%s;\n'
            % (os.path.basename(src), body))
