# Version stamp of the online pack: the same hash as scripts/online_stamp.ps1
# and installer/src/online.rs. Usage: online_stamp.py <source folder> <sdk commit>
import hashlib, os, sys
root, sdk = sys.argv[1], sys.argv[2]
files = []

def add_patches(folder, rel):  # every .patch of the SDK patch series, at any depth
    for e in os.scandir(folder):
        name = e.name.lower()
        if e.is_dir(follow_symlinks=False):
            add_patches(e.path, rel + name + '\\')
        elif name.endswith('.patch'):
            files.append((rel + name, e.path))

def extension(name):  # as Rust's Path::extension: none for ".h", "h" for "a.h"
    before, dot, after = name.rpartition('.')
    return after.lower() if dot and before else ''

add_patches(os.path.join(root, 'patches', 'rexglue-sdk'), '\\patches\\rexglue-sdk\\')
for folder, rel, exts in [(os.path.join(root, 'core', 'WhompaysCoop'), '\\core\\whompayscoop\\', ('cpp', 'h')),
                          (os.path.join(root, 'modding', 'include'), '\\modding\\include\\', ('h',)),
                          (os.path.join(root, 'project', 'src', 'online'), '\\project\\src\\online\\', ('cpp', 'h'))]:
    for e in os.scandir(folder):
        if e.is_file(follow_symlinks=False) and extension(e.name) in exts:
            files.append((rel + e.name.lower(), e.path))
files.sort(key=lambda f: (f[0].encode('utf-8'), f[1]))  # by character code
text = ('sdk %s\n' % sdk).encode()
for key, path in files:
    text += ('== %s ==\n' % key.lstrip('\\').replace('\\', '/')).encode()
    with open(path, 'rb') as f:
        text += f.read().replace(b'\r', b'')
print(hashlib.sha256(text).hexdigest())
