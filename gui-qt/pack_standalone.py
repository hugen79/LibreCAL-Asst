"""Append the deployment folder to the launcher, producing one standalone .exe.

Layout: [ launcher PE ][ payload ][ u64 offset ][ u64 size ][ "LRCLPK1" ]

Payload: u32 count, then per file: u16 nameLen, name (UTF-8, '/'), u64 size, bytes.
"""
import os
import struct
import sys

ROOT = r'LibreCAL-Asst\gui-qt'
LAUNCHER = os.path.join(ROOT, 'launcher.exe')
DEPLOY = os.path.join(ROOT, 'deploy')
OUT = os.path.join(ROOT, 'librecal-asst-standalone.exe')

if not os.path.exists(LAUNCHER):
    sys.exit('launcher.exe not built')
if not os.path.isdir(DEPLOY):
    sys.exit('deploy folder missing')

files = []
for base, dirs, names in os.walk(DEPLOY):
    dirs.sort()
    for n in sorted(names):
        full = os.path.join(base, n)
        rel = os.path.relpath(full, DEPLOY).replace('\\', '/')
        files.append((rel, full))

print(f'packing {len(files)} files from {DEPLOY}')

body = bytearray()
body += struct.pack('<I', len(files))
total = 0
for rel, full in files:
    data = open(full, 'rb').read()
    name = rel.encode('utf-8')
    assert len(name) < 65536, rel
    body += struct.pack('<H', len(name)) + name + struct.pack('<Q', len(data)) + data
    total += len(data)
    print(f'  {rel:40s} {len(data):>10,}')

launcher = open(LAUNCHER, 'rb').read()
offset = len(launcher)
out = bytearray(launcher)
out += body
out += struct.pack('<QQ', offset, len(body))
out += b'LRCLPK1\0'

with open(OUT, 'wb') as f:
    f.write(out)

print(f'\npayload {len(body):,} bytes ({total:,} file bytes)')
print(f'wrote {OUT}  ({len(out):,} bytes, {len(out)/1024/1024:.1f} MiB)')
