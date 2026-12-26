import hashlib, os, sys

EXCLUDE = {'target', 'node_modules', 'build', '.git'}

def digest(path: str) -> str:
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()

def collect(root: str) -> dict:
    out = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in EXCLUDE]
        for name in filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, '/')
            out[rel] = digest(full)
    return out

def main() -> None:
    a, b = collect(sys.argv[1]), collect(sys.argv[2])
    changed = sorted(k for k in a if k in b and a[k] != b[k])
    added = sorted(k for k in b if k not in a)
    removed = sorted(k for k in a if k not in b)
    for label, items in (('changed', changed), ('added', added), ('removed', removed)):
        print(f'== {label} ({len(items)})')
        for k in items:
            print('  ' + k)

if __name__ == '__main__':
    main()