import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CEMU = os.path.join(ROOT, "third_party", "cemu")
MINGW = os.path.join(ROOT, "patches", "cemu-mingw.patch")
OUT = os.path.join(ROOT, "patches", "cemu-sheikah.patch")


def git(*args, cwd=CEMU, check=True):
    r = subprocess.run(["git", *args], cwd=cwd, capture_output=True)
    if check and r.returncode not in (0, 1):
        sys.exit(r.stderr.decode("utf-8", "replace"))
    return r.stdout


def patch_files(path):
    with open(path, "rb") as f:
        return re.findall(rb"^diff --git a/(\S+) b/", f.read(), re.M)


def main():
    mingw = {p.decode() for p in patch_files(MINGW)}
    changed = git("diff", "--name-only").decode().split()
    untracked = git("ls-files", "--others", "--exclude-standard", "--", "src").decode().split()
    parts = []
    with tempfile.TemporaryDirectory() as tmp:
        for name in sorted(mingw):
            dst = os.path.join(tmp, name)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, "wb") as f:
                f.write(git("show", f"HEAD:{name}"))
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", MINGW], cwd=tmp, capture_output=True)
        if r.returncode:
            sys.exit("mingw patch does not apply to HEAD: " + r.stderr.decode())
        for name in sorted(set(changed) | set(untracked)):
            if name in mingw:
                d = git("diff", "--no-index", "--", os.path.join(tmp, name), os.path.join(CEMU, name), cwd=tmp)
                if not d:
                    continue
                lines = d.split(b"\n")
                lines[0] = f"diff --git a/{name} b/{name}".encode()
                for i, line in enumerate(lines[:6]):
                    if line.startswith(b"--- "):
                        lines[i] = f"--- a/{name}".encode()
                    elif line.startswith(b"+++ "):
                        lines[i] = f"+++ b/{name}".encode()
                parts.append(b"\n".join(lines))
            elif name in untracked:
                parts.append(git("diff", "--no-index", "--", "/dev/null", name))
            else:
                parts.append(git("diff", "--", name))
    data = b"".join(p if p.endswith(b"\n") else p + b"\n" for p in parts)
    if "--check" in sys.argv:
        with open(OUT, "rb") as f:
            same = f.read().replace(b"\r\n", b"\n") == data
        print("patch up to date" if same else "patch differs from third_party/cemu")
        sys.exit(0 if same else 1)
    with open(OUT, "wb") as f:
        f.write(data)
    print(f"wrote {OUT} ({len(parts)} files)")


if __name__ == "__main__":
    main()
