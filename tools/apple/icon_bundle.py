import argparse
import json
import pathlib
import plistlib
import shutil
import subprocess


def build_icon_bundle(source, bundle, sdk):
    resources = source / "antumbra/generated/apple"
    bundle.mkdir(parents=True, exist_ok=True)
    targets = ["--target-device", "iphone", "--target-device", "ipad"] if sdk.startswith("iphone") else ["--target-device", "tv"]
    subprocess.run(
        [
            "xcrun", "--sdk", sdk, "actool",
            "--compile", str(bundle),
            "--platform", sdk,
            "--minimum-deployment-target", "17.0",
            *targets,
            str(resources / "LuxIcons.xcassets"),
        ],
        check=True,
    )
    shutil.copy2(resources / "icon_tokens.json", bundle)
    with (bundle / "Info.plist").open("wb") as file:
        plistlib.dump(
            {
                "CFBundleIdentifier": "cat.lux.sdk.icons",
                "CFBundleName": "LuxIcons",
                "CFBundlePackageType": "BNDL",
                "MinimumOSVersion": "17.0",
            },
            file,
        )


def verify_icon_bundle(source, bundle):
    icons = json.loads((source / "design/icons/icons.json").read_bytes())["icons"]
    expected = {
        f"icon.{token}": f"icon_{icon['name']}"
        for icon in icons
        for token in [icon["name"], *icon.get("aliases", [])]
    }
    tokens = json.loads((bundle / "icon_tokens.json").read_bytes())
    if tokens != expected:
        raise ValueError(f"Token map in {bundle} differs from the shared icon set")
    command = ["xcrun", "assetutil", "--info", str(bundle / "Assets.car")]
    renditions = json.loads(subprocess.check_output(command))
    images = {item["Name"] for item in renditions if item.get("AssetType") == "Image"}
    missing = sorted(token for token, name in tokens.items() if name not in images)
    if missing:
        raise ValueError(f"Unresolved image tokens in {bundle}: {', '.join(missing)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Check the packaged Apple icon bundles")
    parser.add_argument("root", type=pathlib.Path)
    parser.add_argument("slices", nargs="+")
    args = parser.parse_args()
    source = pathlib.Path(__file__).resolve().parents[2]
    for slice_name in args.slices:
        verify_icon_bundle(source, args.root / slice_name / "LuxIcons.bundle")
