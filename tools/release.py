"""Cross-build and package the ARMv7-only release with the inMusic SDK."""
import argparse
import importlib.util
import json
import subprocess
import sys
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

from skin import build as build_skin

ROOT = Path(__file__).resolve().parents[1]
SDK_COMMIT = "c2a720c87dd68cec2d95fe0382099f9b279c3707"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path, help=f"MPC Plugin SDK {SDK_COMMIT} checkout")
    parser.add_argument("--zig", type=Path, help="Zig 0.15.2 executable")
    args = parser.parse_args()
    sdk = args.sdk.resolve()
    head = subprocess.check_output(["git", "-C", str(sdk), "rev-parse", "HEAD"], text=True).strip()
    if head != SDK_COMMIT:
        parser.error(f"expected MPC Plugin SDK at {SDK_COMMIT}")

    manifest = json.loads((ROOT / "plugin.json").read_text())
    folder = f"{manifest['manufacturer']} - VST - {manifest['name']}"
    output = ROOT / "build" / folder
    build_skin(ROOT / "skins")
    params = ROOT / "build/params.json"
    native = ROOT / "build/native/vulquencer.so"
    params.unlink(missing_ok=True)
    native.unlink(missing_ok=True)

    argv = [sys.executable, str(sdk / "tools/build.py"), str(ROOT), "--target", "arm32", "--no-validate"]
    if args.zig:
        argv += ["--zig", str(args.zig.resolve())]
    subprocess.run(argv, check=True)

    # The SDK's validator defaults to requiring both architectures. Gen1
    # hardware only needs file32, as documented in its plugin folder format.
    spec = importlib.util.spec_from_file_location("mpc_validate", sdk / "tools/validate.py")
    validator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(validator)
    validator.REQUIRED_PLUGIN_KEYS = tuple(key for key in validator.REQUIRED_PLUGIN_KEYS if key != "file64")
    if not params.is_file():
        raise SystemExit("The native host simulator parameter dump is missing.")
    if validator.validate(str(output), str(params), strict=True):
        raise SystemExit("Plugin package validation failed.")

    # The SDK simulator probes the ABI for params.json. The dedicated host
    # tests also check sequencer MIDI and know which controls are projections
    # of a quantized voice or temporary UI state.
    subprocess.run([ROOT / "tools/test.sh"], check=True)

    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    archive = dist / f"Vulquencer-{manifest['version']}-MPC-Live-ARMv7.zip"
    with ZipFile(archive, "w", ZIP_DEFLATED, compresslevel=9) as package:
        for file in sorted(output.rglob("*")):
            if file.is_file():
                package.write(file, Path("VST2 Plugins") / folder / file.relative_to(output))
        package.write(ROOT / "docs/INSTALL.txt", "INSTALL.txt")
        package.write(ROOT / "vendor/inmusic-sdk-LICENSE", "LICENSES/inmusic-sdk.txt")
        package.write(ROOT / "vendor/msfa-LICENSE", "LICENSES/msfa.txt")
    with ZipFile(archive) as package:
        bad_file = package.testzip()
        if bad_file is not None:
            raise SystemExit(f"Bad ZIP member {bad_file}")
    print(archive)


if __name__ == "__main__":
    main()
