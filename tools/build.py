#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build Terrarium: native build, the parameter check, the touch UI, the full MPC build.

    python3 tools/build.py [SDK build.py options...]

1. The MPC Plugin SDK's tools/build.py --target native (build/params.json, the parameter list).
2. tests/check_params.py: the parameters are the ones of tests/params.lock (projects keep theirs).
3. tools/make_skin.py: skins/ (the SDK build copies it as Plugin Skins/) and preview/.
4. The SDK's tools/build.py with your options (default: native + arm32 + arm64 + validator).
5. LICENSE into the plugin folder: the GPL text travels with the binary (in the SDK zip and the catalog zips).

The SDK is looked for in $SDK, then ../mpc-plugin-builder-sdk.
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SDK = os.path.abspath(os.environ.get("SDK", os.path.join(ROOT, "..", "mpc-plugin-builder-sdk")))


def run(cmd, what):
    if subprocess.run(cmd).returncode != 0:
        sys.exit("ERROR: %s failed (messages above)" % what)


def main():
    args = sys.argv[1:]
    run([sys.executable, os.path.join(SDK, "tools", "build.py"), ROOT, "--target", "native", "--no-ui"], "the native build")
    run([sys.executable, os.path.join(ROOT, "tests", "check_params.py")], "the parameter check")
    run([sys.executable, os.path.join(ROOT, "tools", "make_skin.py")], "make_skin.py")
    if args != ["--target", "native"]:
        run([sys.executable, os.path.join(SDK, "tools", "build.py"), ROOT] + args, "the SDK build")
    folder = os.path.join(ROOT, "build", "Stephane Schmitz - VST - Terrarium")
    if os.path.isdir(folder):
        shutil.copy2(os.path.join(ROOT, "LICENSE"), os.path.join(folder, "LICENSE"))


if __name__ == "__main__":
    main()
