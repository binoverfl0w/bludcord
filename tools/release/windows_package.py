#!/usr/bin/env python3
"""Puts the Windows folder and its zip together from their parts, and refuses when one is missing.

    windows_package.py VERSION [--stage DIR] [--helper DIR]

The stage holds bludcord.exe and bludcord-sticker.exe already made. The helper folder holds bludcord-av.exe,
libdave.dll and licenses/ from the Linux job. Fonts and the program's licenses come from the checkout.
"""
import argparse, os, re, shutil, sys, zipfile

root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# Into the stage from the helper folder, with the names they keep there.
HELPER_FILES = ["bludcord-av.exe", "libdave.dll"]
# Into the stage with the names the releases have always used.
LICENSES = {
    "LICENSE": "bludcord.txt",
    "pkg/LICENSE": "blood.txt",
    "pkg/THIRD-PARTY-NOTICES.md": "blood-third-party.txt",
    "pkg/UNICODE-LICENSE.txt": "UNICODE-LICENSE.txt",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version")
    parser.add_argument("--stage", default=os.path.join(root, "dist", "bludcord"))
    parser.add_argument("--helper", default=os.path.join(root, "dist", "helper"))
    args = parser.parse_args()
    version, stage, helper = args.version, os.path.abspath(args.stage), os.path.abspath(args.helper)
    if not re.fullmatch(r"\d+(?:\.\d+)+", version):
        sys.exit(f"windows_package: {version!r} is not a version")

    want = [
        (os.path.join(stage, "bludcord.exe"), "bludcord.exe"),
        (os.path.join(stage, "bludcord-sticker.exe"), "bludcord-sticker.exe"),
        (os.path.join(helper, "bludcord-av.exe"), "helper/bludcord-av.exe"),
        (os.path.join(helper, "libdave.dll"), "helper/libdave.dll"),
    ]
    missing = [name for path, name in want if not os.path.isfile(path) or os.path.getsize(path) == 0]
    fonts = os.path.join(root, "assets", "fonts")
    if not os.path.isdir(fonts) or not any(os.scandir(fonts)):
        missing.append("assets/fonts")
    for source in LICENSES:
        path = os.path.join(root, source)
        if not os.path.isfile(path) or os.path.getsize(path) == 0:
            missing.append(source)
    helper_licenses = os.path.join(helper, "licenses")
    if not os.path.isdir(helper_licenses) or not any(f.is_file() for f in os.scandir(helper_licenses)):
        missing.append("helper/licenses")
    if missing:
        sys.exit("windows_package: missing: " + ", ".join(missing))

    licenses = os.path.join(stage, "licenses")
    os.makedirs(licenses, exist_ok=True)
    for name in HELPER_FILES:
        shutil.copyfile(os.path.join(helper, name), os.path.join(stage, name))
    shutil.rmtree(os.path.join(stage, "fonts"), ignore_errors=True)
    shutil.copytree(fonts, os.path.join(stage, "fonts"))
    for source, name in LICENSES.items():
        shutil.copyfile(os.path.join(root, source), os.path.join(licenses, name))
    for entry in os.scandir(helper_licenses):
        if entry.is_file():
            shutil.copyfile(entry.path, os.path.join(licenses, entry.name))

    outer = os.path.dirname(stage)
    zip_path = os.path.join(outer, f"bludcord-{version}-windows-x86_64.zip")
    part = zip_path + ".part"
    names = []
    with zipfile.ZipFile(part, "w", zipfile.ZIP_DEFLATED) as z:
        for folder, dirs, files in os.walk(stage):
            dirs.sort()
            for name in sorted(files):
                path = os.path.join(folder, name)
                inner = os.path.relpath(path, stage).replace(os.sep, "/")
                z.write(path, "bludcord/" + inner)
                names.append(inner)
    for required in ["bludcord.exe", "bludcord-sticker.exe", "bludcord-av.exe", "libdave.dll"]:
        if required not in names:
            os.remove(part)
            sys.exit(f"windows_package: {required} did not make it into the zip")
    os.replace(part, zip_path)
    print(f"{zip_path}: {len(names)} files, {os.path.getsize(zip_path)} bytes")


if __name__ == "__main__":
    main()
