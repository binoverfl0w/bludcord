#!/usr/bin/env python3
"""Makes bludcord.exe on Windows of what `blood build --emit-ir --target x86_64-pc-windows-msvc` wrote elsewhere.

    windows.py IR_FOLDER OUT.exe VERSION

There is no Blood compiler for Windows yet, but the one for Linux writes LLVM IR for it, and with it the C of every
package. This compiles both with clang, and links them with the libraries of Visual Studio.
"""
import atexit, concurrent.futures, os, re, shutil, subprocess, sys, tempfile

root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# Of the C library only the part that belongs to Visual Studio is linked in: every Windows has the rest.
LIBS = """advapi32 bcrypt d2d1 d3d12 dcomp dwmapi dwrite dxgi dxguid gdi32 imm32 kernel32 legacy_stdio_definitions libcmt libvcruntime ole32
    oleaut32 shell32 synchronization ucrt user32 uuid windowscodecs ws2_32""".split()


def studio():
    """The environment that Visual Studio's own prompt has."""
    where = os.path.join(os.environ["ProgramFiles(x86)"], "Microsoft Visual Studio", "Installer", "vswhere.exe")
    at = subprocess.run([where, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                        capture_output=True, text=True, check=True).stdout.strip()
    out = subprocess.run(f'"{at}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul && set', shell=True, capture_output=True, text=True, check=True).stdout
    return dict(l.split("=", 1) for l in out.splitlines() if "=" in l)


def main():
    ir, exe, version = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
    env = studio()

    def run(words):
        done = subprocess.run(words, env=env, capture_output=True, text=True)
        return done.returncode, " ".join(words[-3:]) + "\n" + done.stdout + done.stderr

    obj = tempfile.mkdtemp(prefix="bludcord-obj-")
    # Several hundred objects: they go with the end of this, however it ends.
    atexit.register(shutil.rmtree, obj, ignore_errors=True)
    jobs, flags, own = [], [], []
    for line in open(os.path.join(ir, "MANIFEST.txt"), encoding="utf-8"):
        key, _, rest = line.strip().partition(": ")
        if key == "cflags":
            flags = rest.split()
        elif key == "native-cflags":
            own = rest.split()
        elif key == "native-src":
            name = rest.split()[0]
            top = os.path.join(ir, *name.split("/")[:2])
            dirs = [f"-I{d}" for d in (top, os.path.join(top, "win"), os.path.join(top, "mac")) if os.path.isdir(d)]
            jobs.append(["clang", "-c", *own, *dirs, os.path.join(ir, name), "-o", os.path.join(obj, name.replace("/", "_") + ".obj")])
        elif m := re.match(r"(\d{4}-\S+\.ll) \d", line):
            jobs.append(["clang", "-c", *flags, os.path.join(ir, m[1]), "-o", os.path.join(obj, m[1] + ".obj")])

    # C first: it is where something can be wrong.
    for part in ([j for j in jobs if not j[-3].endswith(".ll")], [j for j in jobs if j[-3].endswith(".ll")]):
        bad = 0
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
            for code, said in pool.map(run, part):
                if code or "warning:" in said:
                    print("\n".join(l for l in said.splitlines() if "error:" in l or "warning:" in l)[:8000])
                bad += code != 0
        if bad:
            sys.exit(f"{bad} of {len(part)} were not compiled")

    rc = os.path.join(obj, "bludcord.rc")
    numbers = ",".join(version.split(".") + ["0"])
    icon = os.path.join(root, "assets", "icon", "bludcord.ico").replace("\\", "/")
    with open(rc, "w") as f:
        f.write(f'''1 ICON "{icon}"
1 24 "{os.path.join(root, "tools", "release", "windows.manifest").replace(chr(92), "/")}"
1 VERSIONINFO FILEVERSION {numbers} PRODUCTVERSION {numbers} FILEOS 0x40004 FILETYPE 1
BEGIN
  BLOCK "StringFileInfo" BEGIN BLOCK "040904b0" BEGIN
    VALUE "FileDescription", "bludcord"
    VALUE "ProductName", "bludcord"
    VALUE "FileVersion", "{version}"
    VALUE "ProductVersion", "{version}"
    VALUE "OriginalFilename", "bludcord.exe"
  END END
  BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x409, 1200 END
END
''')
    code, said = run(["llvm-rc", "/FO", rc[:-2] + "res", rc])
    if code:
        sys.exit(said)

    with open(os.path.join(obj, "all.rsp"), "w") as f:
        f.write("\n".join('"' + os.path.join(obj, n).replace("\\", "/") + '"' for n in sorted(os.listdir(obj)) if n.endswith((".obj", ".res"))))
    os.makedirs(os.path.dirname(exe), exist_ok=True)
    code, said = run(["lld-link", "/NOLOGO", "/Brepro", "/SUBSYSTEM:WINDOWS", "/ENTRY:mainCRTStartup", "/STACK:8388608", *(f"/NODEFAULTLIB:{l}" for l in ("msvcrt", "vcruntime", "libucrt")), "/OPT:REF", "/OPT:SAFEICF",
                      "/DEBUG:NONE", "/MANIFEST:NO", f"/OUT:{exe}", *(f"{l}.lib" for l in LIBS), "@" + os.path.join(obj, "all.rsp")])
    if code:
        sys.exit(said[:20000])
    print(f"{exe}: {os.path.getsize(exe) >> 20} MB")


if __name__ == "__main__":
    main()
