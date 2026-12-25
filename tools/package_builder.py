from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GUEST_PREFIX = "CMakeFiles/sheikah_guest.dir/"
STRIP = ["objcopy", "--strip-debug", "-R", ".llvm_addrsig", "-R", ".llvm.call-graph-profile"]


def unescape(tok: str) -> str:
    return re.sub(r"\$(.)", r"\1", tok)


def split_ninja(s: str) -> list[str]:
    return [unescape(t) for t in re.findall(r"(?:\$.|[^\s$])+", s)]


def split_args(s: str) -> list[str]:
    out, cur, quoted, any_ = [], "", False, False
    for ch in s:
        if ch == '"':
            quoted = not quoted
            any_ = True
        elif ch.isspace() and not quoted:
            if cur or any_:
                out.append(cur)
            cur, any_ = "", False
        else:
            cur += ch
    if cur or any_:
        out.append(cur)
    return out


def ninja_edges(build: str) -> dict[str, tuple[list[str], dict[str, str]]]:
    text = open(os.path.join(build, "build.ninja"), encoding="utf-8").read().replace("$\n", "")
    edges = {}
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        line = lines[i]
        i += 1
        if not line.startswith("build "):
            continue
        head, _, rest = line[6:].partition(": ")
        outputs = split_ninja(head)
        inputs = split_ninja(rest.split(" | ")[0].split(" || ")[0])[1:]
        var = {}
        while i < len(lines) and lines[i].startswith("  "):
            k, _, v = lines[i].strip().partition(" = ")
            var[k] = v
            i += 1
        for o in outputs:
            edges[o] = (inputs, var)
    return edges


def quote(a: str) -> str:
    return f'"{a}"' if any(c.isspace() for c in a) or not a else a


def dll_deps(path: str, search: str, seen: set[str]):
    out = subprocess.run(["objdump", "-p", path], capture_output=True, text=True, errors="replace").stdout
    for name in re.findall(r"DLL Name: (\S+)", out):
        cand = os.path.join(search, name)
        if os.path.exists(cand) and cand.lower() not in seen:
            seen.add(cand.lower())
            dll_deps(cand, search, seen)


def copy_rel(src: str, base: str, dest_root: str):
    rel = os.path.relpath(src, base)
    if rel.startswith(".."):
        raise SystemExit(f"error: {src} is outside {base}")
    dst = os.path.join(dest_root, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build")
    ap.add_argument("--out", required=True, help="release folder; the payload goes to <out>/builder")
    args = ap.parse_args()
    build = os.path.abspath(args.build)
    payload = os.path.join(os.path.abspath(args.out), "builder")
    if os.path.exists(payload):
        shutil.rmtree(payload)
    os.makedirs(payload)

    cache = dict(re.findall(r"^(\w+):\w+=(.*)$", open(os.path.join(build, "CMakeCache.txt"), encoding="utf-8").read(), re.M))
    if cache.get("SHEIKAH_PGO") == "generate":
        raise SystemExit("error: package a normal or PGO-use build, not an instrumented one")
    gxx = cache["CMAKE_CXX_COMPILER"]
    msys = os.path.normpath(os.path.join(os.path.dirname(gxx), ".."))
    gendir = cache.get("SHEIKAH_GENERATED_DIR", os.path.join(ROOT, "generated"))
    env = dict(os.environ, PATH=os.path.dirname(gxx) + os.pathsep + os.environ["PATH"])

    edges = ninja_edges(build)
    link_in, link_var = edges["SheikahRecomp.exe"]
    guest_in, guest_var = edges[GUEST_PREFIX + "generated/fn_0000.cpp.obj"]

    clang = "clang" in os.path.basename(gxx).lower()
    drop = ("-fprofile-", "-Wno-coverage-mismatch", "-Wno-missing-profile", "-Wno-profile-instr-", "-Wno-backend-plugin", "-pgso=", "-static-func-")

    def keep(flags: str) -> list[str]:
        return [f for f in split_args(flags) if not f.startswith(drop) and f != "-mllvm"]

    guest_flags = keep(guest_var.get("DEFINES", "") + " " + guest_var["FLAGS"])
    with open(os.path.join(payload, "compile.rsp"), "w", newline="\n") as f:
        f.write(" ".join(guest_flags + ["-I../include", "-Igenerated"]) + "\n")

    app_dir = os.path.join(payload, "app")
    os.makedirs(os.path.join(app_dir, "lib"))
    link = keep(link_var.get("FLAGS", "")) + split_args(link_var.get("LINK_FLAGS", "")) + ["@objects.rsp"]
    toolchain_files: set[str] = set()
    for i, obj in enumerate(o for o in link_in if not o.startswith(GUEST_PREFIX)):
        name = f"{i:03d}_{os.path.basename(obj)}"
        subprocess.run([*STRIP, os.path.join(build, obj), os.path.join(app_dir, name)], check=True, env=env)
        link.append(f"../app/{name}")
    for lib in split_args(link_var.get("LINK_PATH", "") + " " + link_var.get("LINK_LIBRARIES", "")):
        if lib.startswith("-"):
            link.append(lib)
        elif os.path.isabs(lib):
            toolchain_files.add(os.path.normpath(lib))
            link.append("../toolchain/" + os.path.relpath(lib, msys).replace("\\", "/"))
        else:
            dst = os.path.join(app_dir, "lib", os.path.basename(lib))
            subprocess.run([*STRIP, os.path.join(build, lib), dst], check=True, env=env)
            link.append("../app/lib/" + os.path.basename(lib))
    with open(os.path.join(payload, "link.rsp"), "w", newline="\n") as f:
        f.write("\n".join(quote(a) for a in link) + "\n")

    tmp = tempfile.mkdtemp(prefix="sheikah_pkg_")
    try:
        includes = split_args(guest_var.get("INCLUDES", ""))
        for src in ("fn_0000.cpp", "table.cpp"):
            dep = os.path.join(tmp, src + ".d")
            subprocess.run([gxx, *guest_flags, *includes, "-MD", "-MF", dep, "-fsyntax-only", os.path.join(gendir, src)],
                           check=True, env=env)
            deps = open(dep, encoding="utf-8").read().replace("\\\n", " ")
            for h in re.findall(r"(?:\\ |\S)+", deps.split(":", 1)[1]):
                h = os.path.normpath(h.replace("\\ ", " "))
                if os.path.normcase(h).startswith(os.path.normcase(msys)):
                    toolchain_files.add(h)
        trace = subprocess.run([gxx, *split_args(link_var.get("FLAGS", "")), *split_args(link_var.get("LINK_FLAGS", "")),
                                *link_in, *split_args(link_var.get("LINK_PATH", "") + " " + link_var.get("LINK_LIBRARIES", "")),
                                "-Wl,--verbose" if clang else "-Wl,--trace", "-o", os.path.join(tmp, "trace.exe")],
                               cwd=build, capture_output=True, text=True, errors="replace", env=env)
        if trace.returncode != 0:
            raise SystemExit("error: trace link failed:\n" + trace.stderr[-3000:])
        for line in (trace.stdout + trace.stderr).splitlines():
            line = re.sub(r"^\S*lld\S*: Reading ", "", line.strip())
            path = os.path.normpath(re.sub(r"\(.*\)$", "", line))
            if os.path.normcase(path).startswith(os.path.normcase(msys)) and os.path.isfile(path):
                toolchain_files.add(path)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    def tool(q: str) -> str:
        return subprocess.run([gxx, q], capture_output=True, text=True, env=env).stdout.strip()

    programs = [gxx]
    for prog in ("ld.lld",) if clang else ("cc1plus", "collect2", "lto-wrapper", "lto1", "as", "ld"):
        p = tool(f"-print-prog-name={prog}")
        p = shutil.which(p, path=os.path.dirname(gxx)) or p
        if os.path.isabs(p) and os.path.exists(p):
            programs.append(os.path.normpath(p))
        elif clang:
            raise SystemExit(f"error: {prog} not found")
    plugin = tool("-print-file-name=liblto_plugin.dll")
    if os.path.exists(plugin):
        programs.append(os.path.normpath(plugin))
    seen: set[str] = set()
    for p in programs:
        dll_deps(p, os.path.dirname(gxx), seen)
    toolchain_files |= set(programs) | seen
    for f in sorted(toolchain_files):
        copy_rel(f, msys, os.path.join(payload, "toolchain"))

    python = os.path.join(msys, "bin", "python3.exe")
    probe = ("import sys, json, importlib; sys.path.insert(0, sys.argv[1]); "
             "import recompile, regflow, rpx; "
             "[importlib.import_module(m) for m in sys.argv[2:]]; "
             "sys.argv = ['recompile.py', '--help']\n"
             "try: recompile.main()\nexcept SystemExit: pass\n"
             "print(json.dumps([getattr(m, '__file__', None) for m in list(sys.modules.values())]))")
    tool_src = [open(os.path.join(ROOT, "tools", n), encoding="utf-8").read() for n in ("recompile.py", "regflow.py", "patch_sites.py", "rpx.py")]
    mods = sorted({m.split(".")[0] for s in tool_src for m in re.findall(r"^\s*(?:import|from)\s+([\w.]+)", s, re.M)} - {"recompile", "regflow", "rpx", "__future__"})
    out = subprocess.run([python, "-c", probe, os.path.join(ROOT, "tools"), *mods], capture_output=True, text=True, env=env)
    if out.returncode != 0:
        raise SystemExit("error: python probe failed:\n" + out.stderr)
    files = {os.path.normpath(f) for f in json.loads(out.stdout.splitlines()[-1]) if f}
    pylib = [f for f in files if os.path.normcase(f).startswith(os.path.normcase(msys))]
    for f in pylib:
        if os.sep + "encodings" + os.sep in f:
            enc = os.path.dirname(f)
            pylib += [os.path.join(enc, n) for n in os.listdir(enc) if n.endswith(".py")]
            break
    seen = set()
    dll_deps(python, os.path.dirname(python), seen)
    for f in sorted(set(pylib) | seen | {python}):
        copy_rel(f, msys, os.path.join(payload, "python"))
    for pyd in [f for f in pylib if f.endswith(".pyd")]:
        dll_deps(pyd, os.path.dirname(python), seen)
    for f in seen:
        copy_rel(f, msys, os.path.join(payload, "python"))

    os.makedirs(os.path.join(payload, "recompiler"))
    for n in ("recompile.py", "regflow.py", "patch_sites.py", "rpx.py"):
        shutil.copy2(os.path.join(ROOT, "tools", n), os.path.join(payload, "recompiler", n))
    os.makedirs(os.path.join(payload, "include"))
    for n in (n for n in os.listdir(os.path.join(ROOT, "runtime", "include")) if n.endswith(".h")):
        shutil.copy2(os.path.join(ROOT, "runtime", "include", n), os.path.join(payload, "include", n))

    profiles = 0
    if cache.get("SHEIKAH_PGO") == "use":
        pgo = cache.get("SHEIKAH_PGO_DIR", os.path.join(ROOT, "pgo"))
        mangled = os.path.join(pgo, build.replace(":", "~", 1).lstrip("\\/"))
        os.makedirs(os.path.join(payload, "pgo"))
        merged = os.path.join(pgo, "sheikah.profdata")
        if clang and os.path.exists(merged):
            shutil.copy2(merged, os.path.join(payload, "pgo", "sheikah.profdata"))
            profiles = 1
        prefix = GUEST_PREFIX.replace("/", "#") + "generated#"
        for n in os.listdir(mangled) if os.path.isdir(mangled) else []:
            if n.startswith(prefix) and n.endswith(".gcda"):
                shutil.copy2(os.path.join(mangled, n), os.path.join(payload, "pgo", n))
                profiles += 1
        if not profiles:
            raise SystemExit(f"error: no guest profiles under {mangled}")

    lic_src = os.path.join(msys, "share", "licenses")
    lic_dst = os.path.join(os.path.dirname(payload), "licenses", "builder")
    wanted = ("clang", "llvm", "llvm-libs", "lld", "compiler-rt", "gcc", "libgcc", "binutils", "crt", "headers", "winpthreads", "libwinpthread", "zlib", "zstd",
              "libiconv", "libffi", "mpdecimal", "openssl", "bzip2", "xz", "expat", "isl", "mpc", "mpfr", "gmp")
    for n in os.listdir(lic_src) if os.path.isdir(lic_src) else []:
        if n in wanted or re.fullmatch(r"python3\.\d+", n):
            shutil.copytree(os.path.join(lic_src, n), os.path.join(lic_dst, n), dirs_exist_ok=True)

    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import recompile
    version = re.search(r"project\(SheikahRecomp VERSION ([0-9.]+)", open(os.path.join(ROOT, "CMakeLists.txt")).read()).group(1)
    with open(os.path.join(payload, "build.ini"), "w", newline="\n") as f:
        f.write(f"version={version}\nrpx_sha256={recompile.EXPECTED_SHA256}\ncompiler={os.path.basename(gxx)}\n")

    size = sum(os.path.getsize(os.path.join(d, n)) for d, _, ns in os.walk(payload) for n in ns)
    print(f"builder payload: {len(toolchain_files)} toolchain files, {len(pylib)} python files, "
          f"{profiles} profiles, {size / 2**20:.0f} MB in {payload}")


if __name__ == "__main__":
    main()
