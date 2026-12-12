# vcpkg overlay ports

`vcpkg.json` lists this directory under `overlay-ports`. Each port here is a copy of the port at the pinned
`builtin-baseline` or a separately pinned upstream revision with the smallest change that Lux needs. Re-evaluate the
overlays when updating the baseline.

## `sdl3`

Copy of vcpkg's `sdl3` 3.4.18. The only change is that the `x11` feature also sets `SDL_X11_XRANDR=ON`. The stock
port forces XRandR off, and without it SDL's X11 backend reports one generic display with no refresh rate, which the
desktop video output needs ([ADR-0030](../../docs/adr/0030-desktop-graphics-audio-and-ui-renderer.md)). Building it
needs the `libxrandr-dev` system package on Linux.

## `sdl3-shadercross`

Copy of vcpkg's `sdl3-shadercross` 3.0.0-preview2. The only change is that the `version>=` minimums on `directx-dxc`,
`sdl3` and `spirv-cross` are removed. vcpkg resolves a minimum by reading that older version from the vcpkg
repository's history, which the shallow checkout that CI uses does not have. The baseline's own versions of the
three ports (DXC 2026-05-27, SDL 3.4.18 and SPIRV-Cross 1.4.363.0) are newer than the removed minimums (2026-02-20,
3.2.16 and 1.4.309.0), so the dependency graph is the same. The port is a host tool on `x64-linux` only.

## `openssl`

Copy of the vcpkg OpenSSL 3.5 recipe with its source pin updated to 3.5.10 for security fixes.
DTLS negotiation and version-specific methods are disabled as a mitigation for CVE-2026-95690; the
[advisory review](../../docs/native-dependency-advisories.md) records the limits of the verified configuration.
The pinned baseline carries OpenSSL 3.6.5, whose support ended on 2026-11-01, and [ADR-0026](../../docs/adr/0026-network-stack-and-http-transport.md)
requires the desktop transport to ship on a supported series. 3.5 is a long-term support series until 2030-04-08.
This overlay is used instead of a `vcpkg.json` `overrides` entry because an override resolves the older version from
the vcpkg repository's history, which the shallow checkout that CI uses does not have. Remove the overlay when a
baseline bump brings a supported series, and move to the next long-term support series before 2030-04-08.

## `ffmpeg` and `ffmpeg-bin2c`

The FFmpeg overlay narrows the build to the components and licence conditions reviewed in
[ADR-0014](../../docs/adr/0014-dependency-and-licensing-policy.md). Its source pin and the host-only `ffmpeg-bin2c`
overlay both use FFmpeg 9.1; the host tool follows the baseline vcpkg recipe. Keep their source pins aligned.

## `curl`

Copy of the vcpkg curl 8.23.0 recipe at the pinned `builtin-baseline`, with its source pin and SHA-512 updated to
curl 8.24.0 for the 19 advisories that release fixes, listed in the
[advisory review](../../docs/native-dependency-advisories.md). The recipe's `dependencies.patch` applies unchanged.
Remove the overlay when a baseline bump brings curl 8.24.0 or later.

## alsa

The `1.2.17pre1` overlay pins [alsa-lib commit `36c34b2`](https://github.com/alsa-project/alsa-lib/commit/36c34b261b80be2d97bc885fe8ad3894abd22337).
It includes the control, topology and PCM fixes in the [advisory review](../../docs/native-dependency-advisories.md#alsa).
The overlay retains the baseline patches and Linux plug-in paths. Remove it once the baseline includes these fixes.

## directx-dxc

The overlay uses the [vcpkg recipe for DXC v1.10.2611](https://github.com/microsoft/vcpkg/tree/7b9fcfbf913bca780a4b534fb8b7d7d98987f4a7/ports/directx-dxc).
This release updates the SPIRV-Tools revision reported by the dependency scan. Remove the overlay once the
baseline includes this release or later.

## `freetype` and `zlib`

These are source-pinned upstream vcpkg recipes from commit `0e54c56a29db185d784a3afeb864b8ca822c1866`, for
FreeType 2.15.0 and zlib 1.4 security fixes. They preserve the existing builtin baseline, which CI also pins.

## `harfbuzz`

Based on the vcpkg 15.1.0 recipe at commit `0e54c56a29db185d784a3afeb864b8ca822c1866`, updated to HarfBuzz
15.2.0 for the fixes documented in the [advisory review](../../docs/native-dependency-advisories.md).
The clang-cl patch from the 15.1.0 recipe is already present upstream in 15.2.0.
