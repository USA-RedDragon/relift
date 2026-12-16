"""Transfer a plain Wii title data folder while the game is closed.

Example: python3 scripts/wii_save.py import ABCE ./data --nand save/wii
         python3 scripts/wii_save.py export ABCE ./backup --nand save/wii

The destination must be absent or empty. Move an existing save aside first.
Console data.bin archives, disc images and NAND images are not supported.
"""
import argparse
import os
from pathlib import Path
import shutil
import tempfile


def copy_data(source, stage, exporting, length=len('/title/00010000/00000000/data')):
    for item in source.iterdir():
        name = item.name
        if exporting and name.startswith('.rl-'):
            continue
        size = len(os.fsencode(name))
        if (size > 12 or length + size + 1 >= 64 or name.startswith('.')
                or name.endswith((' ', '.')) or any(c in '\\:*?"<>|' or ord(c) < 32 for c in name)
                or item.is_symlink() or getattr(item, 'is_junction', lambda: False)()):
            raise ValueError(f'Not a plain Wii entry: {item}')
        target = stage / name
        if item.is_dir():
            target.mkdir()
            copy_data(item, target, exporting, length + size + 1)
        elif item.is_file():
            with item.open('rb') as src, target.open('xb') as dst:
                shutil.copyfileobj(src, dst)
                dst.flush()
                os.fsync(dst.fileno())
        else:
            raise ValueError(f'Not a plain file: {item}')


def transfer(direction, game, folder, nand):
    if len(game) != 4 or not game.isascii() or not game.isalnum():
        raise ValueError('Use the four-character disc ID, for example ABCE')
    title = nand / 'title' / '00010000' / game.encode('ascii').hex() / 'data'
    for part in (title, *title.parents):
        if part.is_symlink() or getattr(part, 'is_junction', lambda: False)():
            raise ValueError(f'Not a plain NAND path: {part}')
        if part == nand:
            break
    exporting = direction == 'export'
    source, dest = (title, folder) if exporting else (folder, title)
    if not source.is_dir() or source.is_symlink():
        raise ValueError(f'Expected an unpacked data directory: {source}')
    if source.resolve() in dest.resolve().parents or source.resolve() == dest.resolve():
        raise ValueError('Destination must be outside the source')
    if dest.is_symlink() or (dest.exists() and (not dest.is_dir() or any(dest.iterdir()))):
        raise FileExistsError(f'Move the existing save aside first: {dest}')
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.transfer-', dir=dest.parent) as temp:
        stage = Path(temp) / 'data'
        stage.mkdir()
        copy_data(source, stage, exporting)
        if dest.exists():
            dest.rmdir()
        stage.rename(dest)
    return dest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('direction', choices=('import', 'export'))
    parser.add_argument('game')
    parser.add_argument('folder', type=Path)
    parser.add_argument('--nand', type=Path, default=Path(os.getenv('RELIFT_SAVE') or 'save') / 'wii')
    args = parser.parse_args()
    try:
        print(transfer(args.direction, args.game, args.folder, args.nand))
    except (ValueError, OSError) as error:
        parser.error(str(error))
