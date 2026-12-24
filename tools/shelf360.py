#!/usr/bin/env python3
"""A mod as an Xbox 360 game folder, for the 360 emulator in Shelf (Xenia).

    python tools/shelf360.py --game <your Xbox Live download> --exe <nbajam_ofe.exe>
                             --mod <the mod's .pkg> --name "NBA JAM 2020s" --out <folder>

Made on your own computer from your own copy of the game and of the mod. The
result is the game's own, unchanged default.xex with the mod's files in place
of the game's; copy the folder to Games/Xbox 360 in Shelf.

What differs from tools/dlc.py's instance, which does the work:
- the disc's own menu stays (the mod list only works in this port);
- data/ps3 is a real copy, because a USB drive for an Xbox has no links;
- an unpacked game no longer carries its licence, so shelf.txt keeps what the
  download says. A bought copy makes two folders, "<name>" (the full game)
  and "<name> (Trial)", kept separate; one never bought makes only the trial.
"""
import argparse
import shutil
import sys
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
import dlc
import modkit

ARCADE = 0xD0000
if sys.platform != "win32":
    modkit.NO_WINDOW = 0  # there's no such flag elsewhere


def read_download(path):
    """(name, bought) of a Live Arcade download, from its header."""
    with open(path, "rb") as f:
        b = f.read(0x1000)
    if len(b) < 0x1000 or b[:4] not in (b"LIVE", b"PIRS", b"CON "):
        raise ValueError("this isn't an Xbox Live download")
    if int.from_bytes(b[0x344:0x348], "big") != ARCADE:
        raise ValueError("this is an Xbox Live download, but not an Arcade game")
    # 16 licences: who (8 bytes), what they grant (4), flags (4). Bit 0: bought.
    bought = any(int.from_bytes(b[o + 8:o + 12], "big") & 1
                 for o in range(0x22C, 0x32C, 16) if any(b[o:o + 8]))
    return b[0x411:0x511].decode("utf-16-be", "replace").split("\0")[0].strip(), bought


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, help="your NBA JAM: On Fire Edition Xbox Live download")
    ap.add_argument("--exe", required=True, help="OpenJam's nbajam_ofe.exe (it unpacks the download)")
    ap.add_argument("--mod", required=True, help="the mod's .pkg, or its opened USRDIR")
    ap.add_argument("--name", required=True, help="what Shelf calls it")
    ap.add_argument("--out", required=True, help="where the finished folder goes")
    args = ap.parse_args(argv)

    out = Path(args.out).resolve() / dlc.re.sub(r'[<>:"/\\|?*]', "", args.name).strip(" .")
    if out.exists():
        print("{} is already there. Move or remove it first.".format(out))
        return 1
    try:
        title, bought = read_download(args.game)
    except (OSError, ValueError) as e:
        print("{}: {}".format(args.game, e))
        return 1
    print("{} ({})".format(title, "bought" if bought else "trial only"))

    work = Path(args.out).resolve() / "work"
    dlc.GAME_ROOT, dlc.DLC_ROOT = work / "game", work / "mods"
    if not modkit.is_game_folder(dlc.GAME_ROOT):
        dlc.GAME_ROOT.mkdir(parents=True, exist_ok=True)
        if not modkit.unpack_container(args.exe, args.game, dlc.GAME_ROOT):
            print("the download didn't unpack")
            return 1
    mod = dlc.slugify(args.name)
    if dlc.cmd_import(SimpleNamespace(source=args.mod, name=args.name, id=mod, force=True,
                                      version="", author="", notes="")):
        return 1
    if dlc.cmd_instance(SimpleNamespace(mod=mod, out=str(out), include=None, exclude=None, stock_menu=True)):
        return 1

    alias, xenon = out / "data" / "ps3", out / "data" / "xenon"
    if xenon.is_dir():
        if alias.exists() and alias.resolve() == xenon.resolve():
            alias.rmdir() if sys.platform == "win32" else alias.unlink()  # the link, not what it leads to
        if not alias.exists():
            shutil.copytree(xenon, alias)
    # Only this port reads these two.
    (out / dlc.SAVE_MARKER).unlink()
    (out / dlc.SAVE_DIR).rmdir()
    # The trial and the full game are two games in Shelf, each in a folder of
    # its own, so neither can be started as the other and their saves stay
    # apart. The trial is the same files; Shelf starts it with the licence's
    # "bought" bit taken away, and the game runs its own trial with its own
    # limits. A copy that was never bought makes only the trial.
    trial = out.with_name(out.name + " (Trial)")
    if trial.exists():
        print("{} is already there. Move or remove it first.".format(trial))
        return 1
    if bought:
        shutil.copytree(out, trial)
        (out / "shelf.txt").write_text("name={}\nversions=full\n".format(args.name), encoding="utf-8")
    else:
        out.rename(trial)
    (trial / "shelf.txt").write_text("name={} (Trial)\nversions=trial\n".format(args.name), encoding="utf-8")
    for folder in ([out] if bought else []) + [trial]:
        size = sum(p.stat().st_size for p, _ in dlc.rel_files(folder))
        print("done: {} ({:.1f} GB)".format(folder, size / 1e9))
    return 0


if __name__ == "__main__":
    sys.exit(main())
