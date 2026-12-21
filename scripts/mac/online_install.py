# Installs the online pack when its stamp matches the source that was built
# (as scripts/online_pack.ps1). Usage: online_install.py <zip> <dist folder> <wanted stamp>
# Exit code: 0 installed, 3 the pack is for another version of the source.
import os, shutil, sys, zipfile
z = zipfile.ZipFile(sys.argv[1]); dist = sys.argv[2]; wanted = sys.argv[3]
pack_files = [('SaintsRebornOnline.dll',), ('core', 'WhompaysCoop', 'eos', 'EOSSDK-Win64-Shipping.dll')]
# The files of a pack for another version go first, so a refused pack leaves
# online play off, not half on (setup-mac.sh also removes them when it copies
# a new build).
coop = os.path.join(dist, 'core', 'WhompaysCoop')
shutil.rmtree(os.path.join(coop, 'eos'), ignore_errors=True)
for f in (os.path.join(coop, 'eos.ini'), os.path.join(dist, 'SaintsRebornOnline.dll'), os.path.join(dist, 'online_pack.txt')):
    if os.path.isfile(f): os.remove(f)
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
for parts in pack_files:
    if not os.path.isfile(os.path.join(dist, *parts)):
        sys.exit('%s is missing after installing the online pack' % '/'.join(parts))
with open(os.path.join(dist, 'online_pack.txt'), 'w') as f: f.write(wanted)
