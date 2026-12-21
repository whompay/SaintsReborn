# Installs the online pack when its stamp matches the source that was built
# (as scripts/online_pack.ps1). Usage: online_install.py <zip> <dist folder> <wanted stamp>
# Exit code: 0 installed, 3 the pack is for another version of the source.
import os, sys, zipfile
z = zipfile.ZipFile(sys.argv[1]); dist = sys.argv[2]; wanted = sys.argv[3]
have = z.read('stamp.txt').decode().strip()
if have != wanted:
    print('online pack is for another version of the source'); sys.exit(3)
for n in z.namelist():
    rel = n.replace('\\', '/')
    if rel == 'stamp.txt' or rel.endswith('/'): continue
    parts = rel.split('/')
    if rel.startswith('/') or ':' in parts[0] or '..' in parts: sys.exit('bad path in the online pack: ' + rel)
    dest = os.path.join(dist, *parts); os.makedirs(os.path.dirname(dest), exist_ok=True)
    with open(dest, 'wb') as f: f.write(z.read(n))
if not os.path.isfile(os.path.join(dist, 'core', 'WhompaysCoop', 'eos', 'EOSSDK-Win64-Shipping.dll')):
    sys.exit('the Epic DLL is missing after installing the online pack')
with open(os.path.join(dist, 'online_pack.txt'), 'w') as f: f.write(wanted)
