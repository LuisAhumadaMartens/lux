import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess

from icon_bundle import build_icon_bundle


SLICES = {
    "ios-arm64": ("apple-ios-arm64", "iphoneos", "ios", "arm64"),
    "ios-simulator-arm64": (
        "apple-ios-simulator-arm64",
        "iphonesimulator",
        "ios-simulator",
        "arm64",
    ),
    "tvos-arm64": ("apple-tvos-arm64", "appletvos", "tvos", "arm64"),
    "tvos-simulator-arm64": (
        "apple-tvos-simulator-arm64",
        "appletvsimulator",
        "tvos-simulator",
        "arm64",
    ),
}

GENERATED_SWIFT = ("DesignTokens.swift", "ThemeIds.swift", "UiStringCatalogue.swift")
C_API_PREFIX = "_lux_"
DEPLOYMENT_TARGET = "17.0"


def run(command, cwd, environment=None):
    subprocess.run(command, cwd=cwd, env=environment, check=True)


PROBES = {
    "lux_apple_archive_probe": ("umbra_c_api", "C API"),
    "lux_apple_conformance_probe": ("lux_conformance_driver", "Conformance driver"),
}


def archive_closure(build_dir, probe_name="lux_apple_archive_probe"):
    reply_dir = build_dir / ".cmake/api/v1/reply"
    indexes = sorted(reply_dir.glob("index-*.json"), key=lambda path: path.stat().st_mtime_ns)
    if not indexes:
        raise RuntimeError("CMake did not produce an archive dependency codemodel")
    index = json.loads(indexes[-1].read_text(encoding="utf-8"))
    codemodel_file = index["reply"]["client-lux-xcframework"]["codemodel-v2"]["jsonFile"]
    codemodel = json.loads((reply_dir / codemodel_file).read_text(encoding="utf-8"))
    configurations = codemodel["configurations"]
    if len(configurations) != 1:
        raise RuntimeError("Expected a single CMake configuration for an Apple slice")
    targets = {target["name"]: target for target in configurations[0]["targets"]}

    def target_data(name):
        return json.loads((reply_dir / targets[name]["jsonFile"]).read_text(encoding="utf-8"))

    required, label = PROBES[probe_name]
    probe = target_data(probe_name)
    fragments = probe["link"]["commandFragments"]
    archives = {
        (build_dir / value).resolve()
        for fragment in fragments
        if fragment["role"] == "libraries"
        for value in shlex.split(fragment["fragment"])
        if value.endswith(".a")
    }
    api = target_data(required)
    api_archive = (build_dir / api["artifacts"][0]["path"]).resolve()
    if api_archive not in archives:
        raise RuntimeError(f"{label} archive is missing from its CMake link closure")
    missing = sorted(path for path in archives if not path.is_file())
    if missing:
        raise RuntimeError(f"Static libraries are missing: {', '.join(map(str, missing))}")
    return sorted(archives)


def symbol_names(archives, selection):
    output = subprocess.check_output(
        ["xcrun", "nm", selection, "-j", *map(str, archives)], text=True, stderr=subprocess.DEVNULL
    )
    return {line for line in output.splitlines() if line and not line.endswith(":")}


def exported_symbols(engine, driver):
    defined = symbol_names(engine, "-gU")
    public = {name for name in defined if name.startswith(C_API_PREFIX)}
    if not public:
        raise RuntimeError("The engine archives define no C API symbol")
    wanted_by_driver = symbol_names(driver, "-u") - symbol_names(driver, "-gU")
    return sorted(public | (defined & wanted_by_driver))


def prelink(source, build_dir, slice_root, library, sdk, platform, arch):
    engine = archive_closure(build_dir)
    exports = slice_root / "exports.txt"
    exports.write_text(
        "".join(f"{name}\n" for name in exported_symbols(engine, conformance_archives(build_dir))),
        encoding="utf-8",
    )
    sdk_version = subprocess.check_output(
        ["xcrun", "--sdk", sdk, "--show-sdk-version"], cwd=source, text=True
    ).strip()
    merged = slice_root / "Lux.o"
    run(
        [
            "xcrun",
            "ld",
            "-r",
            "-arch",
            arch,
            "-platform_version",
            platform,
            DEPLOYMENT_TARGET,
            sdk_version,
            "-exported_symbols_list",
            str(exports),
            "-o",
            str(merged),
            "-all_load",
            *map(str, engine),
        ],
        source,
    )
    run(["xcrun", "libtool", "-static", "-o", str(library), str(merged)], source)


def write_info(framework, identifier, name, sdk, platform, arch):
    (framework / "Info.plist").write_text(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>"
        f"<key>CFBundleExecutable</key><string>{name}</string>"
        f"<key>CFBundleIdentifier</key><string>{identifier}</string>"
        f"<key>CFBundleName</key><string>{name}</string>"
        "<key>CFBundlePackageType</key><string>FMWK</string>"
        f"<key>MinimumOSVersion</key><string>{DEPLOYMENT_TARGET}</string>"
        f"<key>LuxPlatform</key><string>{platform}</string>"
        f"<key>LuxSDK</key><string>{sdk}</string>"
        f"<key>LuxArchitecture</key><string>{arch}</string>"
        "</dict></plist>\n",
        encoding="utf-8",
    )


def conformance_archives(build_dir):
    engine = set(archive_closure(build_dir))
    archives = [
        path
        for path in archive_closure(build_dir, "lux_apple_conformance_probe")
        if path not in engine
    ]
    if not archives:
        raise RuntimeError("The conformance driver adds no archive to the engine closure")
    return archives


def create_conformance_framework(source, build_root, slice_name, preset, sdk, platform, arch):
    archives = conformance_archives(build_root / preset)
    slice_root = build_root / "conformance-slices" / slice_name
    framework = slice_root / "LuxConformance.framework"
    if slice_root.exists():
        shutil.rmtree(slice_root)
    (framework / "Headers").mkdir(parents=True)
    (framework / "Modules").mkdir()
    library = framework / "LuxConformance"
    run(["xcrun", "libtool", "-static", "-o", str(library), *map(str, archives)], source)
    shutil.copy2(
        source / "test/conformance_driver/include/lux_conformance/driver.h",
        framework / "Headers/driver.h",
    )
    shutil.copy2(source / "tools/apple/LuxConformance.h", framework / "Headers/LuxConformance.h")
    shutil.copy2(source / "tools/apple/conformance.modulemap", framework / "Modules/module.modulemap")
    write_info(framework, "cat.lux.sdk.conformance", "LuxConformance", sdk, platform, arch)
    return framework


def create_framework(source, build_root, slice_name, preset, sdk, platform, arch):
    build_dir = build_root / preset
    query = build_dir / ".cmake/api/v1/query/client-lux-xcframework/codemodel-v2"
    query.parent.mkdir(parents=True, exist_ok=True)
    query.touch()
    run(["cmake", "--preset", preset, "-DLUX_APPLE_ARCHIVE_PROBE=ON"], source)
    run(
        ["cmake", "--build", "--preset", preset, "--target", "umbra_c_api", "lux_conformance_driver", *PROBES],
        source,
    )

    slice_root = build_root / "framework-slices" / slice_name
    framework = slice_root / "Lux.framework"
    if slice_root.exists():
        shutil.rmtree(slice_root)
    (framework / "Headers").mkdir(parents=True)
    (framework / "Modules").mkdir()
    prelink(source, build_dir, slice_root, framework / "Lux", sdk, platform, arch)
    for header in ("abi.h", "c_api.h", "error_codes.h"):
        shutil.copy2(
            source / "umbra/c_api/include/umbra/c_api" / header,
            framework / "Headers" / header,
        )
    shutil.copy2(source / "tools/apple/Lux.h", framework / "Headers" / "Lux.h")
    shutil.copy2(source / "tools/apple/module.modulemap", framework / "Modules/module.modulemap")
    shutil.copy2(source / "tools/apple/PrivacyInfo.xcprivacy", framework / "PrivacyInfo.xcprivacy")
    write_info(framework, "cat.lux.sdk", "Lux", sdk, platform, arch)
    return framework


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=pathlib.Path, required=True)
    parser.add_argument("--build-root", type=pathlib.Path, required=True)
    parser.add_argument("--vcpkg-root", required=True)
    parser.add_argument("--slices", required=True)
    parser.add_argument("--catalyst", choices=("0", "1"), default="0")
    args = parser.parse_args()
    if not args.vcpkg_root or not pathlib.Path(args.vcpkg_root).is_dir():
        raise RuntimeError("VCPKG_ROOT must point to the bootstrapped vcpkg checkout")
    if args.catalyst == "1":
        raise RuntimeError("Mac Catalyst is not available until its vcpkg triplets are reviewed")
    slices = [value for value in args.slices.split(";") if value]
    unknown = sorted(set(slices) - set(SLICES))
    if unknown:
        raise RuntimeError(f"Unsupported Apple slices: {', '.join(unknown)}")

    args.build_root.mkdir(parents=True, exist_ok=True)
    frameworks = []
    conformance = []
    for slice_name in slices:
        preset, sdk, platform, arch = SLICES[slice_name]
        framework = create_framework(
            args.source, args.build_root, slice_name, preset, sdk, platform, arch
        )
        frameworks.extend(["-framework", str(framework)])
        driver = create_conformance_framework(
            args.source, args.build_root, slice_name, preset, sdk, platform, arch
        )
        conformance.extend(["-framework", str(driver)])
        build_icon_bundle(args.source, args.build_root / "ui" / slice_name / "LuxIcons.bundle", sdk)

    xcframework = args.build_root / "Lux.xcframework"
    if xcframework.exists():
        shutil.rmtree(xcframework)
    run(["xcodebuild", "-create-xcframework", *frameworks, "-output", str(xcframework)], args.source)
    conformance_xcframework = args.build_root / "LuxConformance.xcframework"
    if conformance_xcframework.exists():
        shutil.rmtree(conformance_xcframework)
    run(
        ["xcodebuild", "-create-xcframework", *conformance, "-output", str(conformance_xcframework)],
        args.source,
    )
    consumer = args.build_root / "swiftpm-consumer"
    if consumer.exists():
        shutil.rmtree(consumer)
    shutil.copytree(args.source / "tools/apple/swiftpm-consumer", consumer)
    generated = consumer / "Sources/LuxPlayerUI/Generated"
    generated.mkdir(parents=True)
    for name in GENERATED_SWIFT:
        shutil.copy2(args.source / "antumbra/generated" / name, generated / name)
    icons = args.source / "antumbra/generated/apple"
    test_resources = consumer / "Tests/LuxConsumerTests/Resources"
    test_resources.mkdir()
    shutil.copytree(icons / "LuxIcons.xcassets", test_resources / "LuxIcons.xcassets")
    shutil.copy2(icons / "icon_tokens.json", test_resources)
    shutil.copy2(args.source / "test/fixtures/decode/h264_high_bframes.mp4", test_resources)
    shutil.copy2(args.source / "test/fixtures/apple_theme/square.mp4", test_resources)
    for document in sorted((args.source / "test/umbra/player_ui/caption_golden").glob("*.json")):
        shutil.copy2(document, test_resources)
    shutil.copytree(xcframework, consumer / "Frameworks/Lux.xcframework")
    shutil.copytree(conformance_xcframework, consumer / "Frameworks/LuxConformance.xcframework")
    swift_cache = args.build_root / "swiftpm-cache"
    swift_config = args.build_root / "swiftpm-config"
    swift_security = args.build_root / "swiftpm-security"
    module_cache = args.build_root / "swift-module-cache"
    for directory in (swift_cache, swift_config, swift_security, module_cache):
        directory.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment["CLANG_MODULE_CACHE_PATH"] = str(module_cache)
    triples = {
        "ios-arm64": "arm64-apple-ios17.0",
        "ios-simulator-arm64": "arm64-apple-ios17.0-simulator",
        "tvos-arm64": "arm64-apple-tvos17.0",
        "tvos-simulator-arm64": "arm64-apple-tvos17.0-simulator",
    }
    sdk_names = {
        "ios-arm64": "iphoneos",
        "ios-simulator-arm64": "iphonesimulator",
        "tvos-arm64": "appletvos",
        "tvos-simulator-arm64": "appletvsimulator",
    }
    for slice_name in slices:
        sdk_path = subprocess.check_output(
            ["xcrun", "--sdk", sdk_names[slice_name], "--show-sdk-path"],
            cwd=args.source,
            text=True,
        ).strip()
        run(
            [
                "swift",
                "build",
                "--cache-path",
                str(swift_cache),
                "--config-path",
                str(swift_config),
                "--security-path",
                str(swift_security),
                "--disable-sandbox",
                "--build-tests",
                "--package-path",
                str(consumer),
                "--triple",
                triples[slice_name],
                "--sdk",
                sdk_path,
                "--scratch-path",
                str(consumer / "build" / slice_name),
                "-Xswiftc",
                "-warnings-as-errors",
                "-Xswiftc",
                "-strict-concurrency=complete",
                "-Xswiftc",
                "-enable-library-evolution",
            ],
            args.source,
            environment,
        )


if __name__ == "__main__":
    main()
