import os, sys, zipfile

def main() -> None:
    zpath, dst = sys.argv[1], sys.argv[2]
    with zipfile.ZipFile(zpath) as z:
        n = 0
        for info in z.infolist():
            parts = info.filename.split('/', 1)
            if len(parts) < 2 or not parts[1]:
                continue
            target = os.path.join(dst, parts[1])
            if info.is_dir():
                os.makedirs(target, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, 'wb') as f:
                f.write(z.read(info))
            n += 1
    print('files', n)

if __name__ == '__main__':
    main()