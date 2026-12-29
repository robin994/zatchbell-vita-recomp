"""Relink the released program with your own static libraries, into a new VPK."""
import argparse, hashlib, json, shutil, struct, subprocess, sys, tempfile, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
KIT = json.loads((ROOT / 'kit.json').read_text())


def segments(path):
    data = path.read_bytes()
    offset = struct.unpack_from('<I', data, 28)[0]
    size, count = struct.unpack_from('<HH', data, 42)
    result = []
    for index in range(count):
        kind, start, address, _, length, memory, flags, align = struct.unpack_from('<8I', data, offset + index * size)
        result.append([kind, address, length, memory, flags, align, hashlib.sha256(data[start:start + length]).hexdigest()])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vpk', type=Path)
    parser.add_argument('--lib', action='append', default=[], metavar='NAME=PATH', help='replace a library of libs/, e.g. libvitaGL.a=mine.a')
    parser.add_argument('--output', type=Path, default=Path('relinked.vpk'))
    parser.add_argument('--verify-stock', action='store_true', help='check that the result matches the released program')
    args = parser.parse_args()
    if hashlib.sha256(args.vpk.read_bytes()).hexdigest() != KIT['vpk_sha256']:
        parser.error('expected the original ' + KIT['vpk'])
    if args.output.exists():
        parser.error('choose an unused output path')
    libs = {p.name: p for p in (ROOT / 'libs').glob('*.a')}
    for item in args.lib:
        name, _, path = item.partition('=')
        if name not in libs:
            parser.error('unknown library ' + name + '; use one of ' + ', '.join(sorted(libs)))
        libs[name] = Path(path).resolve(strict=True)
    with tempfile.TemporaryDirectory(dir=args.output.resolve().parent) as tmp:
        work = Path(tmp).resolve()
        elf, velf, binary = work / 'zatch', work / 'zatch.velf', work / 'eboot.bin'
        line = [str(libs[x[5:]]) if x.startswith('@lib/') else x for x in KIT['link']]
        subprocess.run(['arm-vita-eabi-g++', *line, '-o', str(elf)], cwd=ROOT, check=True)
        subprocess.run(['vita-elf-create', elf, velf], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(['vita-make-fself', '-c', velf, binary], check=True)
        if args.verify_stock and segments(velf) != KIT['segments']:
            sys.exit('the result differs from the released program')
        data = binary.read_bytes()
        result = work / 'result.vpk'
        with zipfile.ZipFile(args.vpk) as src, zipfile.ZipFile(result, 'w') as dst:
            for info in src.infolist():
                dst.writestr(info, data if info.filename == 'eboot.bin' else src.read(info))
        with result.open('rb') as src, args.output.open('xb') as dst:
            shutil.copyfileobj(src, dst)
    print('matches the released program:' if args.verify_stock else 'written:', args.output)


if __name__ == '__main__':
    main()
