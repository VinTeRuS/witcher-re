#!/usr/bin/env python3
"""Copies a game folder (links are followed) plus extra/ and witcherre.ini to the app's folder on the phone.

usage: push_game.py GAME_DIR EXTRA_DIR INI [check]     ADB_SERIAL picks the phone
Running it again continues: files whose size matches are skipped; afterwards every file's MD5 is compared and a
differing one is copied again. Never starts the app. `check` only compares.
"""
import concurrent.futures, hashlib, os, shlex, subprocess, sys, time

DST = "/sdcard/Android/data/com.witcherre.game/files"
ADB = ["adb"] + (["-s", os.environ["ADB_SERIAL"]] if os.environ.get("ADB_SERIAL") else [])

def sh(cmd):
    return subprocess.run(ADB + ["shell", cmd], capture_output=True, text=True, timeout=1800).stdout

def local(game, extra, ini):
    files = {"witcherre.ini": ini}
    for src, dst in ((game, "game"), (extra, "game/extra")):
        for d, _, names in os.walk(src, followlinks=True):
            for n in names:
                p = os.path.join(d, n)
                files[os.path.normpath(os.path.join(dst, os.path.relpath(p, src)))] = p
    return files

def remote(cmd):  # "<value> <path>" lines -> {relative path: value}
    out = {}
    for line in sh(f"cd {DST} && find witcherre.ini game -type f -exec {cmd} {{}} +").splitlines():
        value, _, path = line.partition(" ")
        out[path.strip()] = value
    return out

def md5(p):
    with open(p, "rb") as f:
        return hashlib.file_digest(f, "md5").hexdigest()

def push(item):
    rel, src = item
    subprocess.run(ADB + ["push", os.path.realpath(src), f"{DST}/{rel}"], capture_output=True, timeout=3600)

def main():
    files = local(*sys.argv[1:4])
    size = {r: os.path.getsize(p) for r, p in files.items()}
    print(len(files), "files,", round(sum(size.values()) / 1e9, 2), "GB", flush=True)
    if sys.argv[4:] != ["check"]:
        dirs = sorted({os.path.dirname(f"{DST}/{r}") for r in files})
        for i in range(0, len(dirs), 100):
            sh("mkdir -p " + " ".join(map(shlex.quote, dirs[i:i + 100])))
        for attempt in range(30):
            have = remote("stat -c '%s %n'")
            todo = [(r, p) for r, p in files.items() if have.get(r) != str(size[r])]
            left = sum(size[r] for r, _ in todo)
            print(time.strftime("%H:%M:%S"), "left:", len(todo), "files,", round(left / 1e9, 2), "GB", flush=True)
            if not todo:
                break
            with concurrent.futures.ThreadPoolExecutor(3) as ex:
                for f in [ex.submit(push, t) for t in sorted(todo, key=lambda t: -size[t[0]])]:
                    try: f.result()
                    except subprocess.TimeoutExpired: pass
            time.sleep(5 if attempt < 3 else 30)
        sh(f"chmod -R a+rwX {os.path.dirname(DST)}")  # adb's files belong to the shell user; the app must read them
    have = remote("md5sum")
    bad = [r for r, p in files.items() if have.get(r) != md5(p)]
    print("MD5 differs or missing:", len(bad), bad[:10], "| extra files on the phone:", len(set(have) - set(files)))
    if bad and sys.argv[4:] != ["check"]:
        for r in bad:
            push((r, files[r]))
        sh(f"chmod -R a+rwX {os.path.dirname(DST)}")
        have = remote("md5sum")
        bad = [r for r in bad if have.get(r) != md5(files[r])]
        print("after a second copy:", len(bad), bad[:10])
    sys.exit(bool(bad))

main()
