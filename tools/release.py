#!/usr/bin/env python3
"""Rilascio in build/release/VERSIONE: la cartella coi file della release (VPK, strumenti, relink kit, SETUP.md, somme), le note (NOTES.md) e uno zip con tutto.

    python3 tools/release.py v0.1.0-beta.1

Prende il VPK e gli oggetti che stanno in build-vita, senza ricompilare; che combacino lo dice relink.py --verify-stock,
lanciato qui alla fine sul kit già compresso. I testi e le licenze sono in docs/release."""
import hashlib
import importlib.util
import io
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

TOP = pathlib.Path(__file__).resolve().parent.parent
SDK = pathlib.Path(os.environ.get("VITASDK", "/usr/local/vitasdk"))
os.environ["VITASDK"] = str(SDK)
os.environ["PATH"] = f"{SDK / 'bin'}:{os.environ['PATH']}"
VGL, BUILD, TEXTS = TOP / "build/vitagl", TOP / "build-vita", TOP / "docs/release"
PRIVATE = re.compile(rb"/Users/(?!runner/)[^\0]*|" + re.escape(pathlib.Path.home().name.encode()))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def zipped(folder, out):
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in sorted(p for p in folder.rglob("*") if p.is_file()):
            info = zipfile.ZipInfo(f"{folder.name}/{f.relative_to(folder)}", (2026, 1, 1, 0, 0, 0))
            info.external_attr = (0o100755 if f.suffix == ".sh" else 0o100644) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, f.read_bytes())


def kit(folder, vpk, fill):
    (folder / "objects").mkdir(parents=True)
    (folder / "libs").mkdir()
    ninja = (BUILD / "build.ninja").read_text().replace("$\n", "")
    inputs, body = re.search(r"^build zatch: CXX_EXECUTABLE_LINKER\S* ([^|]*)[^\n]*\n((?:  .*\n)+)", ninja, re.M).groups()
    var = dict(re.findall(r"^  (\w+) = (.*)$", body, re.M))
    link = [*shlex.split(var["FLAGS"]), *(x for x in shlex.split(var["LINK_FLAGS"]) if "-Map=" not in x)]
    for k, x in enumerate(link):                                             # l'ordine delle funzioni sta in un file: va nel kit
        if x.startswith("-Wl,--section-ordering-file="):
            shutil.copyfile(x.split("=", 1)[1], folder / "order.ld")
            link[k] = "-Wl,--section-ordering-file=order.ld"
    for obj in inputs.split():
        name = pathlib.Path(obj).name.removesuffix(".c.obj") + ".o"
        out = folder / "objects" / name
        assert not out.exists(), name
        subprocess.run(["arm-vita-eabi-strip", "--strip-debug", "-o", out, BUILD / obj], check=True)
        link.append(f"objects/{name}")
    for x in shlex.split(var["LINK_LIBRARIES"]):
        if x.endswith("libvitaGL.a"):
            # senza il debug il linker unisce le stringhe in un altro ordine: resta, col percorso di qui coperto da uno lungo uguale
            here = str(VGL).encode()
            (folder / "libs/libvitaGL.a").write_bytes(pathlib.Path(x).read_bytes().replace(here, b"vitaGL".rjust(len(here), b"/")))
            link.append("@lib/libvitaGL.a")
        elif x in ("-lvitashark", "-lSceShaccCgExt"):
            name = f"lib{x[2:]}.a"
            shutil.copyfile(SDK / "arm-vita-eabi/lib" / name, folder / "libs" / name)
            link.append(f"@lib/{name}")
        else:
            link.append(x)
    # vitaGL: i sorgenti del commit con la nostra modifica (build_vitagl.sh), col suo nome scritto nel Makefile perché qui non c'è .git
    tree = subprocess.run(["git", "-C", VGL, "stash", "create"], check=True, capture_output=True, text=True).stdout.strip() or "HEAD"
    tar = subprocess.run(["git", "-C", VGL, "archive", "--prefix=vitaGL/", tree], check=True, capture_output=True).stdout
    tarfile.open(fileobj=io.BytesIO(tar)).extractall(folder)
    shutil.rmtree(folder / "vitaGL/samples", ignore_errors=True)
    make = folder / "vitaGL/Makefile"
    text, n = make.read_text(), "$(shell git rev-parse --short HEAD)"
    assert n in text
    make.write_text(text.replace(n, fill["VGL7"]))
    shutil.copytree(TEXTS / "LICENSES", folder / "LICENSES")
    for name in ("relink.py", "build-vitagl.sh"):
        shutil.copy(TEXTS / name, folder / name)
    (folder / "README.md").write_text(filled("RELINK.md", fill))
    data = {"vpk": vpk.name, "vpk_sha256": sha(vpk), "link": link, "segments": []}
    (folder / "kit.json").write_text(json.dumps(data))
    spec = importlib.util.spec_from_file_location("relink", folder / "relink.py")
    relink = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(relink)
    data["segments"] = relink.segments(BUILD / "zatch.velf")
    (folder / "kit.json").write_text(json.dumps(data, indent=1))


def filled(name, fill):
    text = (TEXTS / name).read_text(encoding="utf-8")
    for key, value in fill.items():
        text = text.replace(f"@{key}@", value)
    left = re.search(r"@(?!SUMS@)[A-Z]+\d*@", text)
    assert not left, (name, left)
    return text


def main():
    version = sys.argv[1]
    out = TOP / "build/release" / version
    shutil.rmtree(out, ignore_errors=True)
    slug = "zatch-bell-mamodo-fury"
    base = f"{slug}-{version}"
    hub = "https://github.com/robin994/PSVita-Releases"
    repo = "https://github.com/robin994/zatchbell-vita-recomp"           # le release stanno qui; la guida e la tabella nell'hub
    tools = f"{slug}-setup-tools-{version}"
    pack = out / base
    pack.mkdir(parents=True)
    vpk, relink = pack / f"{base}.vpk", pack / f"{base}-relink.zip"
    subprocess.run([sys.executable, "-I", TOP / "tools/check_vpk.py", BUILD / "zatch.vpk"], check=True)
    shutil.copyfile(BUILD / "zatch.vpk", vpk)
    commit = subprocess.run(["git", "-C", VGL, "rev-parse", "HEAD"], check=True, capture_output=True, text=True).stdout.strip()
    fill = {"VERSION": version, "VPK": vpk.name, "KIT": relink.name, "SHA": sha(vpk), "VGL": commit, "VGL7": commit[:7],
            "SLUG": slug, "TOOLS": f"{tools}.zip", "HUB": hub, "REL": f"{repo}/releases/tag/{version}", "DL": f"{repo}/releases/download/{version}"}
    (pack / "SETUP.md").write_text(filled("GUIDE.md", fill), encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        (tmp / tools).mkdir()
        for f in ("tools/english.py", "COPYING", "COPYING.LESSER"):
            shutil.copy(TOP / f, tmp / tools)
        zipped(tmp / tools, pack / f"{tools}.zip")
        kit(tmp / relink.stem, vpk, fill)
        zipped(tmp / relink.stem, relink)
        with zipfile.ZipFile(vpk) as z:
            z.extractall(tmp / "vpk")
        shutil.copytree(pack, tmp / "pack")
        for f in tmp.rglob("*"):                                             # il nome è ammesso solo negli indirizzi delle repo pubbliche
            if f.is_file() and (m := PRIVATE.search(f.read_bytes().replace(b"github.com/robin994/", b""))):
                sys.exit(f"dato privato in {f.name}: {m[0][:80]}")
        zipfile.ZipFile(relink).extractall(tmp / "prova")                    # lo zip così come lo riceve chi lo scarica
        subprocess.run([sys.executable, tmp / "prova" / relink.stem / "relink.py", vpk, "--verify-stock", "--output", tmp / "stock.vpk"], check=True, stderr=subprocess.DEVNULL)
    (pack / "SHA256SUMS.txt").write_text("".join(f"{sha(f)}  {f.name}\n" for f in sorted(pack.iterdir())))
    (out / "NOTES.md").write_text(filled("NOTES.md", fill).replace("@SUMS@", (pack / "SHA256SUMS.txt").read_text().strip()), encoding="utf-8")
    zipped(pack, out / f"{base}.zip")
    for f in sorted(p for p in out.rglob("*") if p.is_file()):
        print(f"{f.stat().st_size:>9}  {f.relative_to(out)}")


if __name__ == "__main__":
    main()
