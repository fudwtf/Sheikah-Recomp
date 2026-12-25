#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from package_builder import ROOT, ninja_edges, quote, split_args

LIBRARY = "game.so"
RECOMPILER = ("recompile.py", "regflow.py", "patch_sites.py", "rpx.py")
GLIBC = re.compile(r"^(ld-linux.*|linux-vdso|libc|libm|libmvec|libdl|librt|libpthread|libresolv|libutil|libanl|libnsl|libBrokenLocale)\.so")
SYSTEM = re.compile(r"^(libstdc\+\+|libgcc_s|libatomic|libvulkan|libGL|libEGL|libGLX|libGLdispatch|libOpenGL|libgbm|libdrm|libX|libxcb|libxkbcommon|"
                    r"libwayland|libdecor|libudev|libdbus|libasound|libpulse|libpipewire|libjack|libnvidia|libsystemd)[\w+-]*\.so")
LINUX_DOCS = ("libboost1.83-dev", "libfmt-dev", "libglm-dev", "glslang-dev", "spirv-tools", "libzstd-dev", "libssl-dev", "zlib1g-dev",
              "libjpeg-turbo8-dev", "libvulkan-dev")


def out(*cmd: str, **more) -> str:
    return subprocess.run(cmd, check=True, capture_output=True, text=True, errors="replace", **more).stdout


def run(*cmd: str, **more):
    done = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **more)
    if done.returncode:
        raise SystemExit(f"error: {' '.join(cmd[:3])} ... failed ({done.returncode}):\n{(done.stdout + done.stderr)[-4000:]}")


def copy(src: str, dst: str) -> str:
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst):
        os.remove(dst)
    shutil.copy2(os.path.realpath(src), dst)
    os.chmod(dst, os.stat(dst).st_mode | 0o200)
    return dst


def without(flags: list[str], heads: tuple[str, ...], pairs: tuple[str, ...]) -> list[str]:
    kept, skip = [], False
    for f in flags:
        if skip:
            skip = False
        elif f in pairs:
            skip = True
        elif not f.startswith(heads):
            kept.append(f)
    return kept


def with_all(flags: list[str], wanted: list[str]) -> list[str]:
    return flags + [w for w in wanted if w not in flags]


def compile_flags(var: dict[str, str]) -> list[str]:
    flags = without(split_args(var.get("DEFINES", "") + " " + var["FLAGS"]),
                    ("-fprofile-", "-Wno-profile-instr-", "-Wno-backend-plugin", "-static-func-", "-pgso=", "-I", "-isystem", "--sysroot"),
                    ("-arch", "-isysroot", "-isystem", "-I", "-mllvm", "-target"))
    flags = [f for f in flags if not f.startswith("--target=")]
    return with_all(flags, ["-nostdinc++", "-nostdlibinc", "-fPIC", "-fvisibility=hidden"])


def link_flags(var: dict[str, str]) -> list[str]:
    flags = split_args(re.sub(r"-Xlinker\s+", "-Wl,", var.get("LINK_FLAGS", "")))
    drop = ("-fprofile-", "-Wl,-rpath", "-Wl,-soname", "-Wl,-dependency", "-Wl,--dependency", "-L", "-l", "-O", "-g", "-D",
            "-march", "-mcpu", "-std", "-f", "-W", "--target=")
    pairs = ("-arch", "-isysroot", "-install_name", "-compatibility_version", "-current_version", "-mllvm", "-target", "-undefined", "-framework")
    own = [f for f in flags if f.startswith("-Wl,") and not f.startswith(drop[:5])
           and "undefined" not in f and "platform_version" not in f]
    rest = without([f for f in flags if not f.startswith("-Wl,")], drop, pairs)
    rest = [f for f in rest if f not in ("-shared", "-dynamiclib", "-bundle", "-nostdlib", "-fuse-ld=lld")]
    return with_all(["-shared", "-nostdlib", "-fuse-ld=lld", *own, *rest], ["-Wl,-Bsymbolic", "-Wl,--build-id=none"])


def is_binary(path: str) -> bool:
    if os.path.islink(path) or not os.path.isfile(path):
        return False
    with open(path, "rb") as f:
        head = f.read(4)
    return head == b"\x7fELF"


def binaries(top: str) -> list[str]:
    return sorted(p for d, _, names in os.walk(top) for n in names if is_binary(p := os.path.join(d, n)))


def parse_ldd(text: str) -> dict[str, str]:
    found = {}
    for line in text.splitlines():
        if m := re.match(r"\s*(\S+) => (.+?) \(0x", line):
            found[m[1]] = m[2]
        elif m := re.match(r"\s*(\S+) => not found", line):
            raise SystemExit(f"error: the library {m[1]} was not found")
    return found


class Bundle:
    def __init__(self, prefix: str = ""):
        self.sources: set[str] = set()
        self.search = ":".join(os.path.join(p, "lib") for p in prefix.split(";") if p)

    def linux(self, programs: list[str], lib_dir: str, skip_system: bool, runpath: str):
        env = dict(os.environ, LD_LIBRARY_PATH=self.search) if self.search else None
        for p in programs:
            for name, src in parse_ldd(out("ldd", p, env=env)).items():
                if GLIBC.match(name) or (skip_system and SYSTEM.match(name)):
                    continue
                dst = os.path.join(lib_dir, name)
                if not os.path.exists(dst):
                    copy(src, dst)
                    run("patchelf", "--set-rpath", "$ORIGIN", dst)
                    self.sources.add(os.path.realpath(src))
        for p in programs:
            run("patchelf", "--set-rpath", runpath, p)


def licences(sources: set[str], extra: tuple[str, ...], prefixes: list[str], to: str):
    os.makedirs(to, exist_ok=True)
    packages = set(extra)
    for s in sources:
        for path in {s, s.replace("/usr/lib/", "/lib/", 1)}:
            asked = subprocess.run(["dpkg-query", "-S", path], capture_output=True, text=True)
            if asked.returncode == 0:
                packages.add(asked.stdout.split(":")[0])
                break
    for p in sorted(packages):
        doc = f"/usr/share/doc/{p}/copyright"
        if os.path.exists(doc):
            copy(doc, os.path.join(to, p, "copyright"))
    for prefix in prefixes:
        top = os.path.join(prefix, "share", "licenses")
        for n in os.listdir(top) if os.path.isdir(top) and prefix not in ("/usr", "/usr/local") else []:
            shutil.copytree(os.path.join(top, n), os.path.join(to, n), dirs_exist_ok=True)


def add_python(python: str, payload: str, bundle: Bundle):
    python = out(python, "-I", "-c", "import sys; print(sys.executable)").strip()
    std, tag = json.loads(out(python, "-I", "-c", "import json, sys, sysconfig; print(json.dumps([sysconfig.get_path('stdlib'), "
                                                  "f'python{sys.version_info[0]}.{sys.version_info[1]}']))"))
    probe = ("import sys, json, importlib; sys.path.insert(0, sys.argv[1]); import recompile, regflow, rpx; "
             "[importlib.import_module(m) for m in sys.argv[2:]]; sys.argv = ['recompile.py', '--help']\n"
             "try: recompile.main()\nexcept SystemExit: pass\n"
             "print(json.dumps([getattr(m, '__file__', None) for m in list(sys.modules.values())]))")
    text = "".join(open(os.path.join(ROOT, "tools", n), encoding="utf-8").read() for n in RECOMPILER)
    mods = sorted({m.split(".")[0] for m in re.findall(r"^\s*(?:import|from)\s+([\w.]+)", text, re.M)} - {n[:-3] for n in RECOMPILER} - {"__future__"})
    listed = json.loads(out(python, "-I", "-B", "-X", "frozen_modules=off", "-c", probe, os.path.join(ROOT, "tools"), *mods).splitlines()[-1])
    std = os.path.realpath(std)
    files = {p for f in listed if f and (p := os.path.realpath(f)).startswith(std + os.sep)}
    enc = os.path.join(std, "encodings")
    files |= {os.path.join(enc, n) for n in os.listdir(enc) if n.endswith(".py")}
    files |= {os.path.join(std, n) for n in ("os.py", "LICENSE.txt") if os.path.exists(os.path.join(std, n))}
    home = os.path.join(payload, "python")
    modules = []
    for f in sorted(files):
        dst = copy(f, os.path.join(home, "lib", tag, os.path.relpath(f, std)))
        if is_binary(dst):
            modules.append((dst, f))
            bundle.sources.add(f)
    os.makedirs(os.path.join(home, "lib", tag, "lib-dynload"), exist_ok=True)
    exe = copy(python, os.path.join(home, "bin", "python3"))
    bundle.sources.add(os.path.realpath(python))
    bundle.linux([exe], os.path.join(home, "lib"), False, "$ORIGIN/../lib")
    bundle.linux([m for m, _ in modules], os.path.join(home, "lib"), False, "$ORIGIN/../..")
    licence = os.path.join(std, "LICENSE.txt")
    if os.path.exists(licence):
        copy(licence, os.path.join(payload, "licenses", "python", "LICENSE.txt"))


def add_toolchain(clang: str, lld: str, payload: str, bundle: Bundle):
    top = os.path.join(payload, "toolchain")
    compiler, linker = os.path.realpath(clang), os.path.realpath(lld)
    bundle.sources |= {compiler, linker}
    resources = out(clang, "-print-resource-dir").strip()
    cc = copy(compiler, os.path.join(top, "bin", "clang++"))
    ld = copy(linker, os.path.join(top, "bin", "ld.lld"))
    bundle.linux([cc, ld], os.path.join(top, "lib"), False, "$ORIGIN/../lib")
    shutil.copytree(os.path.join(resources, "include"), os.path.join(top, "lib", "clang", os.path.basename(resources), "include"),
                    ignore=shutil.ignore_patterns("openmp_wrappers", "cuda_wrappers", "llvm_libc_wrappers", "ppc_wrappers", "llvm_offload_wrappers", "hlsl*",
                                                  "opencl*", "riscv*", "sifive*", "altivec*", "vecintrin*", "wasm*", "*.pcm"))


def strip(path: str):
    run("strip", "--strip-debug", path)


def make_payload(args, build: str, payload: str, version: str) -> Bundle:
    os.makedirs(payload)
    edges = ninja_edges(build)
    unit = next((v for o, (_, v) in edges.items() if re.search(r"game\.dir/.*fn_0000\.cpp\.o$", o)), None)
    library = next((v for o, (_, v) in edges.items() if os.path.basename(o) == LIBRARY and "LINK_FLAGS" in v), None)
    if unit is None or library is None:
        raise SystemExit(f"error: build.ninja has no target that makes {LIBRARY}")
    with open(os.path.join(payload, "compile.rsp"), "w", newline="\n") as f:
        f.write(" ".join(map(quote, compile_flags(unit))) + "\n")
    with open(os.path.join(payload, "link.rsp"), "w", newline="\n") as f:
        f.write("\n".join(map(quote, link_flags(library))) + "\n")
    bundle = Bundle()
    add_toolchain(args.clang, args.lld, payload, bundle)
    add_python(args.python, payload, bundle)
    for n in RECOMPILER:
        copy(os.path.join(ROOT, "tools", n), os.path.join(payload, "recompiler", n))
    shutil.copytree(os.path.join(ROOT, "runtime", "include"), os.path.join(payload, "include"))
    if args.profile and os.path.exists(args.profile):
        copy(args.profile, os.path.join(payload, "pgo", "sheikah.profdata"))
    import recompile
    with open(os.path.join(payload, "build.ini"), "w", newline="\n") as f:
        f.write(f"version={version}\nrpx_sha256={recompile.EXPECTED_SHA256}\ncompiler=clang++\n")
    return bundle


def try_payload(payload: str):
    with tempfile.TemporaryDirectory(prefix="sheikah_try_") as tmp:
        env = {"PATH": "/usr/bin:/bin", "HOME": tmp, "PYTHONHOME": os.path.join(payload, "python")}
        python, compiler = os.path.join(payload, "python", "bin", "python3"), os.path.join(payload, "toolchain", "bin", "clang++")
        run(python, "-X", "utf8", "-B", os.path.join(payload, "recompiler", "recompile.py"), "--help", env=env, cwd=tmp)
        run(sys.executable, os.path.join(ROOT, "tools", "blank_code.py"), os.path.join(tmp, "generated"))
        flags = ["@" + os.path.join(payload, "compile.rsp"), "-I" + os.path.join(payload, "include"), "-isystem", os.path.join(payload, "include", "alone"),
                 "-Igenerated"]
        profile = os.path.join(payload, "pgo", "sheikah.profdata")
        if os.path.exists(profile):
            flags += ["-fprofile-use=" + profile, "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date", "-Wno-backend-plugin"]
        objects = []
        for src in ("generated/fn_0000.cpp", "generated/table.cpp", os.path.join(payload, "include", "game_library.cpp")):
            objects.append(os.path.basename(src) + ".o")
            run(compiler, *flags, "-c", src, "-o", objects[-1], env=env, cwd=tmp)
        run(compiler, "@" + os.path.join(payload, "link.rsp"), *objects, "-o", LIBRARY, env=env, cwd=tmp)
        if not is_binary(os.path.join(tmp, LIBRARY)):
            raise SystemExit("error: the packaged compiler made no library")
    print("the packaged recompiler, compiler and linker work without the system's headers")


def add_common(to: str):
    for n in os.listdir(os.path.join(ROOT, "assets")):
        src = os.path.join(ROOT, "assets", n)
        shutil.copytree(src, os.path.join(to, n)) if os.path.isdir(src) else shutil.copy2(src, to)
    shutil.copytree(os.path.join(ROOT, "licenses"), os.path.join(to, "licenses"))
    for n in ("README.md", "THIRD_PARTY_NOTICES.md", "recomplauncher.json"):
        shutil.copy2(os.path.join(ROOT, n), to)
    if os.path.isdir(os.path.join(ROOT, "docs")):
        shutil.copytree(os.path.join(ROOT, "docs"), os.path.join(to, "docs"))
    shutil.copy2(os.path.join(ROOT, "runtime", "res", "icon.png"), to)


def fill_licences(args, to: str, game: Bundle, builder: Bundle, payload: str):
    prefixes = [p for p in args.prefix.split(";") if p]
    licences(game.sources, LINUX_DOCS, prefixes, to)
    licences(builder.sources, (), [], os.path.join(to, "builder"))
    own = os.path.join(payload, "licenses")
    if os.path.isdir(own):
        shutil.copytree(own, os.path.join(to, "builder"), dirs_exist_ok=True)
        shutil.rmtree(own)


def package_linux(args, build: str, dest: str, version: str) -> list[str]:
    add_common(dest)
    programs = [copy(os.path.join(build, n), os.path.join(dest, n)) for n in ("SheikahRecomp", "SheikahBuilder")]
    for p in programs:
        strip(p)
    game = Bundle(args.prefix)
    game.linux(programs, os.path.join(dest, "lib"), True, "$ORIGIN/lib")
    tar = shutil.which("bsdtar")
    if not tar:
        raise SystemExit("error: bsdtar not found (libarchive-tools)")
    game.sources.add(os.path.realpath(tar))
    game.linux([copy(tar, os.path.join(dest, "bsdtar"))], os.path.join(dest, "lib", "unpack"), False, "$ORIGIN/lib/unpack")
    payload = os.path.join(dest, "builder")
    builder = make_payload(args, build, payload, version)
    fill_licences(args, os.path.join(dest, "licenses"), game, builder, payload)
    try_payload(payload)
    run(os.path.join(dest, "bsdtar"), "--version", env={})

    archive = os.path.join(args.out, f"SheikahRecomp-{version}-linux-x64.tar.gz")

    def plain(t: tarfile.TarInfo) -> tarfile.TarInfo:
        t.uid = t.gid = 0
        t.uname = t.gname = "root"
        return t

    with tarfile.open(archive, "w:gz") as t:
        t.add(dest, os.path.basename(dest), filter=plain)
    made = [archive]
    if args.appimagetool:
        with tempfile.TemporaryDirectory(prefix="sheikah_app_", dir=args.out) as tmp:
            app = os.path.join(tmp, "AppDir")
            shutil.copytree(dest, app, symlinks=True)
            shutil.copy2(os.path.join(ROOT, "packaging", "AppRun"), app)
            os.chmod(os.path.join(app, "AppRun"), 0o755)
            shutil.copy2(os.path.join(ROOT, "packaging", "sheikah-recomp.desktop"), app)
            for n in ("sheikah-recomp.png", ".DirIcon"):
                shutil.copy2(os.path.join(ROOT, "runtime", "res", "icon.png"), os.path.join(app, n))
            image = os.path.join(args.out, f"SheikahRecomp-{version}-linux-x86_64.AppImage")
            more = ["--runtime-file", os.path.abspath(args.appimage_runtime)] if args.appimage_runtime else []
            run(os.path.abspath(args.appimagetool), "--no-appstream", *more, app, image, env=dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1"))
            os.chmod(image, 0o755)
            made.append(image)
    return made


def main():
    ap = argparse.ArgumentParser(description="Packages a Linux build.")
    ap.add_argument("--build", default="build")
    ap.add_argument("--out", default="dist")
    ap.add_argument("--clang", help="clang++ that is packed for the player; the build's own compiler if left out")
    ap.add_argument("--lld", help="ld.lld that is packed for the player")
    ap.add_argument("--python", default=sys.executable, help="Python that is packed for the player")
    ap.add_argument("--profile", default=os.path.join(ROOT, "pgo", "sheikah.profdata"))
    ap.add_argument("--prefix", default="", help="folders with own builds of libraries, separated by ;")
    ap.add_argument("--appimagetool")
    ap.add_argument("--appimage-runtime")
    args = ap.parse_args()
    if os.name != "posix":
        raise SystemExit("error: use tools/package.ps1 on Windows")
    build = os.path.abspath(args.build)
    args.out = os.path.abspath(args.out)
    cache = dict(re.findall(r"^(\w+):\w+=(.*)$", open(os.path.join(build, "CMakeCache.txt"), encoding="utf-8").read(), re.M))
    if cache.get("SHEIKAH_PGO") == "generate":
        raise SystemExit("error: package a normal or PGO-use build, not an instrumented one")
    args.prefix = args.prefix or cache.get("CMAKE_PREFIX_PATH", "")
    args.clang = shutil.which(args.clang or cache["CMAKE_CXX_COMPILER"])
    if not args.clang:
        raise SystemExit("error: clang++ not found")
    name = "ld.lld"
    beside = os.path.join(os.path.dirname(os.path.realpath(args.clang)), name)
    args.lld = args.lld or (beside if os.path.exists(beside) else shutil.which(name))
    if not args.lld:
        raise SystemExit(f"error: {name} not found")
    version = re.search(r"project\(SheikahRecomp VERSION ([0-9.]+)", open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read()).group(1)
    dest = os.path.join(args.out, f"SheikahRecomp-{version}")
    if os.path.exists(dest):
        shutil.rmtree(dest)
    os.makedirs(dest)
    for path in package_linux(args, build, dest, version):
        print(f"packaged {path} ({os.path.getsize(path) / 2**20:.1f} MB)")


if __name__ == "__main__":
    main()
