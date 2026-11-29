#!/usr/bin/env python3
"""schema-aliases.py SCHEMA_DIR NEW_PREFIX OLD_PREFIX

For every NEW_PREFIX* schema in SCHEMA_DIR, write a copy under the GNOME id it
replaced (OLD_PREFIX*), at the same path. Outside software that still asks for the
GNOME id (extensions, Tweaks, ...) then reads and writes the same values.
Enum and flags definitions are left out of the copies (they would be duplicates);
the copies keep referring to the new enum ids. Build-time only."""
import os, re, sys

schema_dir, new, old = sys.argv[1:4]
attr = re.compile(r'\b(id|schema|extends)="' + re.escape(new) + r'([^"]*)"')

for name in sorted(os.listdir(schema_dir)):
    if not (name.startswith(new) and name.endswith('.gschema.xml')):
        continue
    src = open(os.path.join(schema_dir, name)).read()
    if '<schema' not in src:
        continue
    out = re.sub(r'<(enum|flags)\b.*?</\1>\s*', '', src, flags=re.S)
    # only Nitronic's own schemas get an alias; others in the same file stay single
    out = re.sub(r'<schema\b[^>]*\bid="(?!' + re.escape(new) + r')[^"]*".*?</schema>\s*', '', out, flags=re.S)
    out = attr.sub(lambda m: f'{m.group(1)}="{old}{m.group(2)}"', out)
    # sorts after the files defining the enums it refers to (schemas compile in name order)
    dest = os.path.join(schema_dir, 'zz-compat-' + old + name[len(new):])
    open(dest, 'w').write(out)
    print(f'schema alias: {dest}')
