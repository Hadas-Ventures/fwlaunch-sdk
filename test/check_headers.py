"""Fails if the core includes anything but itself, Pigweed, nanopb, coreMQTT and C++."""

import pathlib
import re
import sys

ROOT = pathlib.Path(sys.argv[1])
ALLOWED = re.compile(r'^(pw_\w+/.*|pb(_encode|_decode|_common)?\.h|core_mqtt\w*\.h|fwlaunch/.*|'
                     r'device/v1/device\.pwpb\.h)$')
# Standard headers that exist on every chip. No sockets, threads or files.
STANDARD = set('''algorithm array atomic bit cstddef cstdint cstdio cstring optional string_view
    stdbool.h stddef.h stdint.h type_traits'''.split())

own = {path.name for path in (ROOT / 'src').iterdir()}
files = [path for path in ROOT.rglob('*') if path.suffix in ('.h', '.cc', '.c')]
bad = []
for path in files:
    for number, line in enumerate(path.read_text().splitlines(), 1):
        if match := re.match(r'\s*#\s*include\s*([<"])([^>"]+)[>"]', line):
            kind, name = match.groups()
            if not (name in STANDARD if kind == '<' else name in own or ALLOWED.match(name)):
                bad.append(f'{path}:{number}: {name}')
        elif re.match(r'\s*#\s*include', line):
            bad.append(f'{path}:{number}: cannot tell what this includes')
print('\n'.join(bad) or f'{len(files)} files checked')
sys.exit(bool(bad) or not files)
