#!/usr/bin/env python3
"""Reproducible-build test (1.0d).

Builds the same source twice, in two fresh directories with different
absolute paths (and different path lengths), each with its own dependency
download, and compares every file the two builds produce.

    python tools/repro_test.py                  # committed HEAD, release + test variants
    python tools/repro_test.py --worktree       # the working tree, incl. uncommitted changes
    python tools/repro_test.py --copy-deps      # copy the verified third_party/ instead of downloading
    python tools/repro_test.py --release        # also build and compare `build.py release` artifacts
    python tools/repro_test.py --external-build-dir --version-tag +repro
                                                # 1.0e knobs: build B uses an AURORA_BUILD_DIR
                                                # outside its tree; both get AURORA_VERSION_TAG

Sources are exported with `git archive` (or, with --worktree, the files
`git ls-files` lists), so nothing from build/ or third_party/ leaks in.
Both builds get the same SOURCE_DATE_EPOCH and AURORA_BUILD_ID (the
commit's time and short hash); everything else - directory, path length,
file modification times, the order the filesystem lists files - differs.

Every file under each build/ is compared byte for byte. A few build-system
bookkeeping files legitimately contain the build directory (compiler
dependency files, flag stamps, linker response files); those are compared
after replacing the directory with a placeholder, and the report lists them
separately. Any other difference fails the test.

Results: build/test-results/repro.json (per-file SHA-256 of build A, the list of
differences, and the environment).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402

ROOT = env.ROOT
OUT = env.BUILD / "test-results"

# Bookkeeping files that record absolute paths by design. They are compared
# with the build directory replaced by "<ROOT>". Nothing that ends up in an
# image or a release artifact is in this list.
PATH_BEARING_SUFFIXES = (".d", ".rsp", "flags.txt", ".stamp", ".list")  # 1.1: abt input lists


def git(*args, cwd=ROOT, **kw):
    return subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True, **kw).stdout


def export_tree(dest: Path, worktree: bool):
    dest.mkdir(parents=True)
    if worktree:
        names = git("ls-files", "-z", "--cached", "--others", "--exclude-standard").split(b"\0")
        for n in names:
            if not n:
                continue
            rel = n.decode()
            src = ROOT / rel
            if not src.is_file():
                continue  # deleted but not yet committed
            out = dest / rel
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, out)
    else:
        data = git("archive", "--format=tar", "HEAD")
        tar = dest.parent / (dest.name + ".tar")
        tar.write_bytes(data)
        with tarfile.open(tar) as tf:
            tf.extractall(dest, filter="data")
        tar.unlink()


def path_forms(root: Path):
    s = str(root)
    forms = {s, s.replace("\\", "/"), s.replace("\\", "\\\\")}
    # Also the forms clang writes into dependency files (escaped spaces).
    forms |= {f.replace(" ", "\\ ") for f in list(forms)}
    return sorted(forms, key=len, reverse=True)


def normalise(data: bytes, root: Path, build: Path = None) -> bytes:
    if build is not None and build != root / "build":
        for f in path_forms(build):
            # Same separator as the ROOT form of a default build/ would have.
            sep = "\\\\" if "\\\\" in f else "\\" if "\\" in f else "/"
            to = ("<ROOT>" + sep + "build").encode()
            data = data.replace(f.encode(), to)
            data = data.replace(f.lower().encode(), to)
        # The flag stamps of an external build also record the extra
        # -ffile-prefix-map options that exist only because of that path.
        data = re.sub(rb"-ffile-prefix-map=<ROOT>[\\/]+build=\./build ", b"", data)
    for f in path_forms(root):
        data = data.replace(f.encode(), b"<ROOT>")
        data = data.replace(f.lower().encode(), b"<ROOT>")
    return data


def tree_files(build: Path):
    return {p.relative_to(build).as_posix(): p for p in sorted(build.rglob("*")) if p.is_file()}


COPIED = []  # dependencies that had to be copied instead of downloaded


def fetch_step(tree: Path, lf, envvars):
    """tools/fetch_deps.py in `tree`, retried; a dependency that still
    cannot be downloaded (lua.org times out at times) is copied from this
    checkout's hash-verified third_party/ and recorded in the result."""
    py = sys.executable
    for attempt in range(3):
        r = subprocess.run([py, "tools/fetch_deps.py"], cwd=tree, stdout=lf, stderr=subprocess.STDOUT, env=envvars)
        if r.returncode == 0:
            return True
        lf.write(f"[fetch attempt {attempt + 1} failed]\n")
        lf.flush()
    for d in sorted((ROOT / "third_party").iterdir()):
        dst = tree / "third_party" / d.name
        if d.is_dir() and (d / ".verified").exists() and not (dst / ".verified").exists():
            if dst.exists():
                shutil.rmtree(dst)
            shutil.copytree(d, dst)
            COPIED.append(f"{tree.parent.name}: {d.name}")
            lf.write(f"[copied verified {d.name} from {ROOT / 'third_party'}]\n")
    r = subprocess.run([py, "tools/fetch_deps.py"], cwd=tree, stdout=lf, stderr=subprocess.STDOUT, env=envvars)
    return r.returncode == 0


def run_build(tree: Path, steps, log: Path, envvars):
    py = sys.executable
    with open(log, "w", encoding="utf-8", errors="replace") as lf:
        for step in steps:
            lf.write(f"$ {' '.join(step)}\n")
            lf.flush()
            t = time.time()
            if step == ["tools/fetch_deps.py"]:
                ok = fetch_step(tree, lf, envvars)
            else:
                ok = subprocess.run([py, *step], cwd=tree, stdout=lf, stderr=subprocess.STDOUT,
                                    env=envvars).returncode == 0
            lf.write(f"[{'ok' if ok else 'failed'}, {time.time() - t:.1f} s]\n")
            lf.flush()
            if not ok:
                return False
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--worktree", action="store_true", help="build the working tree instead of HEAD")
    ap.add_argument("--copy-deps", action="store_true",
                    help="copy the hash-verified third_party/ instead of downloading it again in each tree")
    ap.add_argument("--variants", nargs="+", default=["release", "test"])
    ap.add_argument("--release", action="store_true", help="also run `build.py release` and compare its artifacts")
    ap.add_argument("--keep", action="store_true", help="keep the two build directories")
    ap.add_argument("--base", help="parent directory for the two trees (default: a new temp directory)")
    ap.add_argument("--external-build-dir", action="store_true",
                    help="build B into an AURORA_BUILD_DIR outside its tree (1.0e); must still match build A")
    ap.add_argument("--version-tag", default="", help="AURORA_VERSION_TAG for both builds (1.0e)")
    a = ap.parse_args()

    commit = git("rev-parse", "HEAD").decode().strip()
    short = git("rev-parse", "--short", "HEAD").decode().strip()
    epoch = git("log", "-1", "--format=%ct", "HEAD").decode().strip()
    dirty = bool(git("status", "--porcelain").strip())
    build_id = short + ("-dirty" if a.worktree and dirty else "")

    base = Path(a.base) if a.base else Path(tempfile.mkdtemp(prefix="aurora-repro-"))
    base.mkdir(parents=True, exist_ok=True)
    # Different names and lengths, so a leaked path changes offsets as well as bytes.
    trees = [base / "a" / "src", base / "build-b-longer" / "aurora-os"]
    builds = [t / "build" for t in trees]
    if a.external_build_dir:
        builds[1] = base / "build-b-longer" / "elsewhere" / "out"
    for t in trees + builds:
        if t.exists():
            shutil.rmtree(t)

    # The caller's AURORA_BUILD_DIR / AURORA_VERSION_TAG (1.0e) must not
    # leak in: both trees would otherwise build into the same directory.
    envvars = {k: v for k, v in os.environ.items() if k not in ("AURORA_BUILD_DIR", "AURORA_VERSION_TAG")}
    if a.version_tag:
        envvars["AURORA_VERSION_TAG"] = a.version_tag
    envvars.update(SOURCE_DATE_EPOCH=epoch, AURORA_BUILD_ID=build_id, AURORA_COMMIT=commit,
                   PYTHONDONTWRITEBYTECODE="1")
    steps = []
    if not a.copy_deps:
        steps.append(["tools/fetch_deps.py"])
    steps.append(["tools/build.py", "build", "--variant", *a.variants])
    if a.release:
        steps.append(["tools/build.py", "release", "--no-sign"])

    print(f"repro: {'working tree' if a.worktree else 'HEAD'} {commit[:12]} (dirty={dirty}), "
          f"SOURCE_DATE_EPOCH={epoch}, AURORA_BUILD_ID={build_id}")
    for i, t in enumerate(trees):
        export_tree(t, a.worktree)
        if a.copy_deps:
            shutil.copytree(ROOT / "third_party", t / "third_party")
        print(f"  tree {'AB'[i]}: {t}")

    # The two builds run one after the other so that they cannot share
    # anything through timing; each is a fresh process tree.
    OUT.mkdir(parents=True, exist_ok=True)
    ok_builds = []
    for i, t in enumerate(trees):
        log = OUT / f"repro-build-{'ab'[i]}.log"
        t0 = time.time()
        bt = t.parent / "tmp"
        bt.mkdir(exist_ok=True)
        # Different time zone and temporary directory per build as well.
        benv = dict(envvars, TZ=["UTC", "EST+5"][i], TMP=str(bt), TEMP=str(bt), TMPDIR=str(bt))
        if builds[i] != t / "build":
            benv["AURORA_BUILD_DIR"] = str(builds[i])
            print(f"  build {'AB'[i]}: AURORA_BUILD_DIR={builds[i]}")
        ok = run_build(t, steps, log, benv)
        print(f"  build {'AB'[i]}: {'ok' if ok else 'FAILED'} in {time.time() - t0:.0f} s (log {log})")
        ok_builds.append(ok)
    if not all(ok_builds):
        sys.exit("repro: a build failed; see the logs")

    fa, fb = tree_files(builds[0]), tree_files(builds[1])
    only_a = sorted(set(fa) - set(fb))
    only_b = sorted(set(fb) - set(fa))
    identical, differ, path_only = [], [], []
    hashes = {}
    for rel in sorted(set(fa) & set(fb)):
        da, db = fa[rel].read_bytes(), fb[rel].read_bytes()
        hashes[rel] = hashlib.sha256(da).hexdigest()
        if da == db:
            identical.append(rel)
        elif rel.endswith(PATH_BEARING_SUFFIXES) and normalise(da, trees[0], builds[0]) == normalise(db, trees[1], builds[1]):
            path_only.append(rel)
        else:
            differ.append(rel)

    key = [r for r in sorted(fa) if r.endswith((".img", ".elf")) or "/dist/" in r or r.startswith("release-")]
    print(f"\n{len(identical)} files identical, {len(path_only)} bookkeeping files differ only by the build path, "
          f"{len(differ)} differ, {len(only_a)} only in A, {len(only_b)} only in B")
    for rel in key:
        if rel in hashes:
            print(f"  {'same' if rel in identical else 'DIFF'}  {hashes[rel][:16]}  {rel}")
    for rel in differ[:50]:
        print(f"  DIFFERS: {rel}")
    for rel in only_a[:20]:
        print(f"  only in A: {rel}")
    for rel in only_b[:20]:
        print(f"  only in B: {rel}")
    # Artifacts that must exist and be compared (1.6 HarfBuzz C++ object,
    # stb_image decoder, generated bidi tables, the subset CJK font; 1.8
    # observability programs); a build that silently skipped one would
    # otherwise still pass.
    required = ["cjk/NotoSansCJKjp-Aurora.otf"]
    for v in a.variants:
        required += [f"{v}/user/gui/obj/harfbuzz.o", f"{v}/user/gui/obj/user_gui_common_image.c.o",
                     f"{v}/gen/unicode_tables.c", f"{v}/user/gui/viewer", f"{v}/user/gui/a11y",
                     f"{v}/user/trace", f"{v}/user/prof", f"{v}/kernel.elf", f"{v}/initramfs.img"]
    missing = [r for r in required if r not in identical]
    print(f"required artifacts identical: {len(required) - len(missing)}/{len(required)}")
    for rel in missing:
        print(f"  MISSING OR DIFFERENT: {rel}")
    passed = not differ and not only_a and not only_b and not missing
    result = dict(passed=passed, commit=commit, worktree=a.worktree, dirty=dirty, source_date_epoch=epoch,
                  build_id=build_id, external_build_dir=a.external_build_dir, version_tag=a.version_tag,
                  builds=[str(b) for b in builds], variants=a.variants, release=a.release, copy_deps=a.copy_deps,
                  trees=[str(t) for t in trees], deps_copied=COPIED, identical=len(identical), path_only=path_only,
                  differ=differ, only_a=only_a, only_b=only_b, sha256=hashes,
                  host=dict(python=sys.version.split()[0], platform=sys.platform,
                            clang=env.clang(), clang_version=env.tool_version(env.clang()),
                            toolchain_mismatches=env.toolchain_mismatches()))
    (OUT / "repro.json").write_text(json.dumps(result, indent=1))
    if COPIED:
        print(f"dependencies copied after failed downloads: {', '.join(COPIED)}")
    print(f"\nrepro: {'PASS - byte-identical' if passed else 'FAIL'} (details: {OUT / 'repro.json'})")
    if not a.keep and passed:
        shutil.rmtree(base, ignore_errors=True)
    elif not passed:
        print(f"kept {base} for inspection")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
