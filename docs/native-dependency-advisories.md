# Native dependency advisory review

This is the 5 December 2026 review for issue #615. It compares FFmpeg 9.0.2
and OpenSSL 3.5.4 with the upgraded FFmpeg 9.1 and OpenSSL 3.5.10 overlays.
The [overlay recipes](../cmake/ports/README.md) pin the sources. The FFmpeg
host tool `ffmpeg-bin2c` is also pinned to 9.1.

The review combines 118 FFmpeg and 71 OpenSSL matches from exact-commit OSV
queries with 52 additional FFmpeg identifiers from an NVD CPE query. An
NVD-only identifier here is absent from that OSV query, not necessarily
absent from OSV itself. Advisory database matching can over-report or miss
findings. Severity is the recorded CVSS base severity, not necessarily the
upstream project's severity rating. CVSS versions and assessors may differ.

The [FFmpeg port](../cmake/ports/ffmpeg/portfile.cmake) disables network,
protocols, programs, and avfilter. It starts with `--disable-everything` and
enables only the [listed components](../cmake/ports/ffmpeg/components.txt).
The macOS arm64 build's generated configuration was checked; the old port
used the same exclusions. This is build-specific evidence, not proof about
other configurations. Enabled code may still be unreachable in Lux; turned off
entry points can share internal code with enabled components.

An exemption in this document means a scoped review observation, not an
automated scanner waiver. The native scan supports separate, expiring Git
exemptions scoped to the advisory, source commit, port, installed version,
triplet, and exact feature set. Each entry requires a reason and evidence.
Every installed use of a matched commit must be covered. See
[the scan documentation](dependency-security.md#exemptions).
No observation here alone creates a waiver. Do not waive an unverified finding;
recheck observations after changing versions, build features, advisory data,
or triplets.

## Test and example submodules

The [10 December scan](https://github.com/LuisAhumadaMartens/lux/actions/runs/48635806673)
reports advisories against OpenSSL and nghttp2 Git submodule commits. The native
exemptions cover the exact matches in installed inventories with the core
feature alone, including the
[8 December Linux TSan inventory](https://github.com/LuisAhumadaMartens/lux/actions/runs/47966502663). The upstream archive checksums match
both recipes. The OpenSSL archive contains no files under `cloudflare-quiche`
or `pyca-cryptography`, and the nghttp2 archive contains no files under
`third-party/mruby`. The same pins and core-only feature sets appear in the
[Intel macOS patent-free scan](https://github.com/LuisAhumadaMartens/lux/actions/runs/48681637187/job/149701881594).

- The [OpenSSL 3.5.10 recipe](../cmake/ports/openssl/portfile.cmake) uses the
  release archive and builds with `no-tests` for all targets. The affected
  submodules belong to OpenSSL's interoperability tests.
- The [nghttp2 1.70.0 recipe](https://github.com/microsoft/vcpkg/blob/9a5dfef5d1a0438a7d24856a85bd60f309d355e9/ports/nghttp2/portfile.cmake)
  uses the release archive and builds with `ENABLE_LIB_ONLY=ON` and
  `BUILD_TESTING=OFF`. The affected mruby submodule belongs to the optional
  HTTP/2 proxy application.

## FFmpeg priority findings

The table covers every high or critical FFmpeg finding in the two input sets.
For 9.0.2, an NVD range or an OSV commit match is advisory evidence, not
proof that Lux reaches the flaw. The component column describes the inspected
macOS arm64 configuration unless it explicitly says otherwise.

The NVD descriptions for CVE-2026-125201 and CVE-2026-125203 exclude 9.0.2,
while one OSV Git range includes that commit. Treat the old version as
uncertain rather than resolving the conflict by assumption.

| Advisory | Severity | Inspected component / status | 9.1 evidence |
|---|---|---|---|
| [CVE-2026-107696](https://osv.dev/vulnerability/CVE-2026-107696) | High 7.1 | RTSP demuxer and network turned off; protocol-helper reachability not established. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125181](https://osv.dev/vulnerability/CVE-2026-125181) | High 7.3 | FLIC decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125201](https://osv.dev/vulnerability/CVE-2026-125201) | High 7.3 | Vulkan turned off; 9.0.2 affected range conflicts. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125202](https://osv.dev/vulnerability/CVE-2026-125202) | High 7.3 | VAAPI turned off; HEVC software decoder is enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125203](https://osv.dev/vulnerability/CVE-2026-125203) | High 8.5 | Cook decoder turned off; 9.0.2 affected range conflicts. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125204](https://osv.dev/vulnerability/CVE-2026-125204) | High 7.3 | libwebp encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125208](https://osv.dev/vulnerability/CVE-2026-125208) | High 7.3 | V4L2 encoder not enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125210](https://osv.dev/vulnerability/CVE-2026-125210) | High 7.3 | libaribcaption decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125211](https://osv.dev/vulnerability/CVE-2026-125211) | High 7.3 | libaribcaption decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125212](https://osv.dev/vulnerability/CVE-2026-125212) | High 7.3 | VideoToolbox and encoders turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125213](https://osv.dev/vulnerability/CVE-2026-125213) | High 7.3 | PSD decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125214](https://osv.dev/vulnerability/CVE-2026-125214) | High 7.3 | Blu-ray PCM decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125218](https://osv.dev/vulnerability/CVE-2026-125218) | High 7.3 | APNG encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125219](https://osv.dev/vulnerability/CVE-2026-125219) | High 7.3 | VDPAU turned off; HEVC software decoder is enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125222](https://osv.dev/vulnerability/CVE-2026-125222) | High 7.3 | HAP decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125227](https://osv.dev/vulnerability/CVE-2026-125227) | High 7.3 | JPEG coded-bitstream writer; shared-code reachability unassessed. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125229](https://osv.dev/vulnerability/CVE-2026-125229) | High 8.5 | Huffyuv and FFVHUFF decoders turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125233](https://osv.dev/vulnerability/CVE-2026-125233) | High 8.5 | DVB subtitle encoder not enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125235](https://osv.dev/vulnerability/CVE-2026-125235) | High 7.3 | QSV turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125239](https://osv.dev/vulnerability/CVE-2026-125239) | High 7.3 | DXVA2 turned off; HEVC software decoder is enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125241](https://osv.dev/vulnerability/CVE-2026-125241) | High 7.3 | FLIC decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125248](https://osv.dev/vulnerability/CVE-2026-125248) | High 7.3 | Vulkan and encoders turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125249](https://osv.dev/vulnerability/CVE-2026-125249) | High 7.3 | Vulkan turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125250](https://osv.dev/vulnerability/CVE-2026-125250) | High 8.5 | GIF encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125251](https://osv.dev/vulnerability/CVE-2026-125251) | High 7.3 | VVC decoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125256](https://osv.dev/vulnerability/CVE-2026-125256) | High 7.3 | RISC-V Huffyuv encoder; encoder turned off on inspected macOS build. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125257](https://osv.dev/vulnerability/CVE-2026-125257) | High 7.3 | Nellymoser encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125259](https://osv.dev/vulnerability/CVE-2026-125259) | High 8.5 | ProRes encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125260](https://osv.dev/vulnerability/CVE-2026-125260) | High 7.3 | EXR encoder turned off. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125262](https://osv.dev/vulnerability/CVE-2026-125262) | High 8.5 | LCEVC decoder not enabled. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-125269](https://osv.dev/vulnerability/CVE-2026-125269) | High 7.3 | h264_metadata bitstream filter turned off; shared code not fully assessed. | No OSV match for 9.1; fix not independently verified. |
| [CVE-2026-145314](https://osv.dev/vulnerability/CVE-2026-145314) | High 7.2 | MPEG-1/2 video decoder turned off; NVD lists 9.1 as fixed. | NVD lists 9.1 as fixed. |
| [CVE-2025-25469](https://nvd.nist.gov/vuln/detail/CVE-2025-25469) | High 8.8 | IAMF utility; old and new release applicability unverified. | Date-based Git CPE is ambiguous; inspect fix ancestry. |
| [CVE-2026-125196](https://nvd.nist.gov/vuln/detail/CVE-2026-125196) | High 7.8 | liboapv turned off; encoders not enabled. | NVD lists through 9.0.2; fix not independently verified. |
| [CVE-2026-135706](https://nvd.nist.gov/vuln/detail/CVE-2026-135706) | High 7.8 | libmodplug turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135709](https://nvd.nist.gov/vuln/detail/CVE-2026-135709) | High 7.8 | OGG muxer turned off; OGG demuxer is enabled. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135722](https://nvd.nist.gov/vuln/detail/CVE-2026-135722) | High 8.5 | WAV muxer turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135723](https://nvd.nist.gov/vuln/detail/CVE-2026-135723) | High 7.8 | IMF demuxer turned off; shared helper reachability unassessed. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135725](https://nvd.nist.gov/vuln/detail/CVE-2026-135725) | High 8.5 | RTMP protocol turned off; shared helper reachability unassessed. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135734](https://nvd.nist.gov/vuln/detail/CVE-2026-135734) | High 8.5 | deflicker filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135736](https://nvd.nist.gov/vuln/detail/CVE-2026-135736) | Critical 9.8 | deband filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135737](https://nvd.nist.gov/vuln/detail/CVE-2026-135737) | High 8.5 | tmidequalizer filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135738](https://nvd.nist.gov/vuln/detail/CVE-2026-135738) | High 8.5 | signalstats filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135739](https://nvd.nist.gov/vuln/detail/CVE-2026-135739) | High 8.3 | scale filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135740](https://nvd.nist.gov/vuln/detail/CVE-2026-135740) | High 8.5 | readeia608 filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135742](https://nvd.nist.gov/vuln/detail/CVE-2026-135742) | High 8.7 | zmq and azmq filters; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |
| [CVE-2026-135743](https://nvd.nist.gov/vuln/detail/CVE-2026-135743) | Critical 9.2 | dynaudnorm filter; avfilter turned off. | NVD describes versions before 9.1; fix not independently verified. |

## FFmpeg enabled or shared paths

These medium-severity findings deserve review even where the precise Lux
trigger remains unverified. A source comparison is evidence of a fix, not
proof that a particular input reaches the old code.

| Advisory | Severity | Scope and disposition |
|---|---|---|
| [CVE-2026-107678](https://osv.dev/vulnerability/CVE-2026-107678) | Medium 5.7 | MOV demuxer enabled; [9.1 source](https://github.com/FFmpeg/FFmpeg/blob/n9.1/libavutil/encryption_info.c) uses iterative cleanup. |
| [CVE-2026-125183](https://osv.dev/vulnerability/CVE-2026-125183) | Medium 6.8 | HEVC decoder enabled; 9.1 source contains the [PPS parsing fix](https://github.com/FFmpeg/FFmpeg/commit/f9f732b444a2fc27dcc4fe52084d3d435f827864). |
| [CVE-2026-125185](https://osv.dev/vulnerability/CVE-2026-125185) | Medium 6.8 | HEVC decoder enabled; T.35 reachability unverified. 9.1 source contains the [film-grain fix](https://github.com/FFmpeg/FFmpeg/commit/b8daf520dd03f6139aa053acb768f3c4594599d9). |
| [CVE-2026-125221](https://osv.dev/vulnerability/CVE-2026-125221) | Medium 6.8 | FLAC parser enabled; 9.1 source contains the [recursion fix](https://github.com/FFmpeg/FFmpeg/commit/972fe1ccd326538fe9a6b5d5094b7880b5443429). |
| [CVE-2026-125223](https://nvd.nist.gov/vuln/detail/CVE-2026-125223) | Medium 5.7 | VP9 decoder enabled; 9.1 source routes the described tile error through CBS cleanup. |
| [CVE-2026-125253](https://osv.dev/vulnerability/CVE-2026-125253) | Medium 5.8 | VP9 coded-bitstream code; advisory requires a 32-bit build. Other triplets are unverified; 9.1 source contains the [bounds fix](https://github.com/FFmpeg/FFmpeg/commit/6280907da48c4dd78f95ef5c713a29c7702153a3). |
| [CVE-2026-135724](https://nvd.nist.gov/vuln/detail/CVE-2026-135724) | Medium 5.7 | MOV demuxer enabled; HEIF allocation-failure path unverified. The upstream fix commit is an ancestor of 9.1. |
| [CVE-2026-135733](https://nvd.nist.gov/vuln/detail/CVE-2026-135733) | Medium 6.9 | The zmq filters require avfilter, turned off locally. The [9.1 source](https://github.com/FFmpeg/FFmpeg/blob/n9.1/libavfilter/f_zmq.c) still binds to all interfaces by default; it lacks the [upstream fix](https://github.com/FFmpeg/FFmpeg/commit/d3f2940e0eac5288c040f5b04e264692b6c61cd4). NVD's description includes 9.1 but its CPE excludes it. |

For the VP9 cleanup, compare the [upstream fix](https://github.com/FFmpeg/FFmpeg/commit/bcce3232016695f5e482867519c45727a0a2a2c9)
with the [9.1 source](https://github.com/FFmpeg/FFmpeg/blob/n9.1/libavcodec/vp9.c).
The [HEIF fix](https://github.com/FFmpeg/FFmpeg/commit/403b3c294f765a0a3395cb3ffb72e23d8633cb56)
is an ancestor of the 9.1 tag according to the GitHub compare API.

## Remaining FFmpeg findings

Each configuration observation below is for FFmpeg 9.1 on macOS arm64.
The named generated `CONFIG_` flags are zero. They identify an entry point or
feature mentioned in the advisory; they do not prove that shared code is
unreachable. The 9.0.2 overlay used the same component exclusions. No 9.1
fix has been independently verified for these rows. An NVD description or
OSV range ending at 9.0.2 is not by itself proof of a code fix.

| Advisory | Severity | Local configuration observation |
|---|---|---|
| [CVE-2025-25468](https://nvd.nist.gov/vuln/detail/CVE-2025-25468) | Medium 6.5 | Date-based Git CPE does not establish release applicability; source ancestry unverified. |
| [CVE-2026-107675](https://osv.dev/vulnerability/CVE-2026-107675) | Medium 6.0 | `CONFIG_LIBSSH_PROTOCOL` off; shared-code reachability unverified. |
| [CVE-2026-107676](https://osv.dev/vulnerability/CVE-2026-107676) | Medium 4.8 | Shared code or entry path and reachability unverified. |
| [CVE-2026-107677](https://osv.dev/vulnerability/CVE-2026-107677) | Medium 5.7 | `CONFIG_DASH_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-125064](https://osv.dev/vulnerability/CVE-2026-125064) | Medium 6.8 | `CONFIG_ADPCM_G726_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125065](https://osv.dev/vulnerability/CVE-2026-125065) | Medium 6.8 | `CONFIG_EATGV_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125066](https://osv.dev/vulnerability/CVE-2026-125066) | Medium 6.8 | `CONFIG_CLJR_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125067](https://osv.dev/vulnerability/CVE-2026-125067) | Medium 6.8 | `CONFIG_VBLE_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125068](https://osv.dev/vulnerability/CVE-2026-125068) | Medium 6.8 | `CONFIG_BINK_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125069](https://osv.dev/vulnerability/CVE-2026-125069) | Medium 5.7 | `CONFIG_MOTIONPIXELS_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125070](https://osv.dev/vulnerability/CVE-2026-125070) | Medium 6.8 | `CONFIG_EATQI_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125071](https://osv.dev/vulnerability/CVE-2026-125071) | Medium 5.7 | `CONFIG_JV_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125072](https://osv.dev/vulnerability/CVE-2026-125072) | Medium 5.7 | `CONFIG_MP3ADU_DECODER`, `CONFIG_MP3ADUFLOAT_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125073](https://osv.dev/vulnerability/CVE-2026-125073) | Medium 6.8 | `CONFIG_IMC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125095](https://osv.dev/vulnerability/CVE-2026-125095) | Medium 4.8 | `CONFIG_C93_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125096](https://osv.dev/vulnerability/CVE-2026-125096) | Medium 4.8 | `CONFIG_TIERTEXSEQVIDEO_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125097](https://osv.dev/vulnerability/CVE-2026-125097) | Medium 4.8 | `CONFIG_RAWVIDEO_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125098](https://osv.dev/vulnerability/CVE-2026-125098) | Medium 4.8 | `CONFIG_WEBP_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125099](https://osv.dev/vulnerability/CVE-2026-125099) | Medium 4.8 | `CONFIG_GEM_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125100](https://osv.dev/vulnerability/CVE-2026-125100) | Medium 4.8 | `CONFIG_EXR_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125101](https://osv.dev/vulnerability/CVE-2026-125101) | Medium 4.8 | `CONFIG_VMNC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125102](https://osv.dev/vulnerability/CVE-2026-125102) | Medium 4.8 | `CONFIG_TAK_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125103](https://osv.dev/vulnerability/CVE-2026-125103) | Medium 4.8 | `CONFIG_ALS_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125104](https://osv.dev/vulnerability/CVE-2026-125104) | Medium 6.8 | `CONFIG_APE_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125170](https://osv.dev/vulnerability/CVE-2026-125170) | Medium 4.8 | `CONFIG_TARGA_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125171](https://osv.dev/vulnerability/CVE-2026-125171) | Medium 6.9 | `CONFIG_MPC7_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125172](https://nvd.nist.gov/vuln/detail/CVE-2026-125172) | Medium 6.9 | `CONFIG_LIBXEVD_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125173](https://nvd.nist.gov/vuln/detail/CVE-2026-125173) | Medium 6.8 | `CONFIG_LIBXEVD_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125175](https://osv.dev/vulnerability/CVE-2026-125175) | Medium 4.8 | `CONFIG_FLASHSV_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125176](https://osv.dev/vulnerability/CVE-2026-125176) | Medium 4.8 | `CONFIG_FLASHSV2_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125177](https://osv.dev/vulnerability/CVE-2026-125177) | Medium 4.8 | `CONFIG_MSCC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125178](https://osv.dev/vulnerability/CVE-2026-125178) | Medium 6.9 | `CONFIG_TDSC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125179](https://osv.dev/vulnerability/CVE-2026-125179) | Medium 4.8 | `CONFIG_VQA_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125180](https://osv.dev/vulnerability/CVE-2026-125180) | Medium 6.8 | Shared code or entry path and reachability unverified. |
| [CVE-2026-125182](https://osv.dev/vulnerability/CVE-2026-125182) | Medium 4.8 | `CONFIG_COOK_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125184](https://osv.dev/vulnerability/CVE-2026-125184) | Medium 4.8 | `CONFIG_CSCD_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125186](https://osv.dev/vulnerability/CVE-2026-125186) | Medium 5.7 | `CONFIG_DTS2PTS_BSF` off; shared-code reachability unverified. |
| [CVE-2026-125187](https://osv.dev/vulnerability/CVE-2026-125187) | Medium 6.8 | `CONFIG_TTA_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125188](https://osv.dev/vulnerability/CVE-2026-125188) | Low 2.0 | `CONFIG_PRORES_AW_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125189](https://osv.dev/vulnerability/CVE-2026-125189) | Medium 5.7 | `CONFIG_LCEVC_METADATA_BSF` off; shared-code reachability unverified. |
| [CVE-2026-125190](https://osv.dev/vulnerability/CVE-2026-125190) | Medium 4.8 | `CONFIG_MVC2_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125191](https://osv.dev/vulnerability/CVE-2026-125191) | Medium 5.7 | `CONFIG_V4L2_M2M` off; shared-code reachability unverified. |
| [CVE-2026-125192](https://osv.dev/vulnerability/CVE-2026-125192) | Medium 4.8 | `CONFIG_DXA_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125193](https://osv.dev/vulnerability/CVE-2026-125193) | Medium 6.9 | `CONFIG_BITPACKED_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125194](https://osv.dev/vulnerability/CVE-2026-125194) | Medium 6.8 | `CONFIG_PCM_DVD_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125195](https://osv.dev/vulnerability/CVE-2026-125195) | Low 2.0 | `CONFIG_ADPCM_MS_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125197](https://osv.dev/vulnerability/CVE-2026-125197) | Medium 6.9 | `CONFIG_ZLIB_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125198](https://osv.dev/vulnerability/CVE-2026-125198) | Low 2.0 | `CONFIG_MEDIACODEC` off; shared-code reachability unverified. |
| [CVE-2026-125199](https://osv.dev/vulnerability/CVE-2026-125199) | Medium 6.8 | `CONFIG_VC1_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125200](https://osv.dev/vulnerability/CVE-2026-125200) | Medium 6.8 | `CONFIG_LIBX265_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125205](https://osv.dev/vulnerability/CVE-2026-125205) | Medium 6.8 | `CONFIG_AV1_FRAME_MERGE_BSF` off; shared-code reachability unverified. |
| [CVE-2026-125206](https://osv.dev/vulnerability/CVE-2026-125206) | Low 2.0 | `CONFIG_PRORES_KS_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125207](https://osv.dev/vulnerability/CVE-2026-125207) | Medium 6.8 | `CONFIG_INTERPLAY_ACM_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125215](https://osv.dev/vulnerability/CVE-2026-125215) | Medium 5.7 | Shared code or entry path and reachability unverified. |
| [CVE-2026-125216](https://osv.dev/vulnerability/CVE-2026-125216) | Medium 6.8 | `CONFIG_DPX_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125217](https://osv.dev/vulnerability/CVE-2026-125217) | Medium 4.8 | `CONFIG_ROQ_DPCM_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125220](https://osv.dev/vulnerability/CVE-2026-125220) | Medium 6.8 | `CONFIG_MIMIC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125224](https://osv.dev/vulnerability/CVE-2026-125224) | Medium 6.8 | `CONFIG_VORBIS_PARSER` off; shared-code reachability unverified. |
| [CVE-2026-125225](https://osv.dev/vulnerability/CVE-2026-125225) | Medium 6.8 | `CONFIG_AAC_ADTSTOASC_BSF` off; shared-code reachability unverified. |
| [CVE-2026-125226](https://osv.dev/vulnerability/CVE-2026-125226) | Medium 6.8 | `CONFIG_SBG_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-125230](https://osv.dev/vulnerability/CVE-2026-125230) | Medium 6.8 | `CONFIG_PCM_RECHUNK_BSF` off; shared-code reachability unverified. |
| [CVE-2026-125231](https://osv.dev/vulnerability/CVE-2026-125231) | Medium 6.8 | `CONFIG_ADPCM_ADX_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125232](https://osv.dev/vulnerability/CVE-2026-125232) | Medium 6.8 | `CONFIG_MPEGVIDEOENC` off; shared-code reachability unverified. |
| [CVE-2026-125234](https://osv.dev/vulnerability/CVE-2026-125234) | Medium 6.8 | `CONFIG_WAVPACK_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125236](https://osv.dev/vulnerability/CVE-2026-125236) | Medium 4.8 | `CONFIG_VVC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125237](https://osv.dev/vulnerability/CVE-2026-125237) | Medium 5.7 | `CONFIG_DPX_VULKAN_HWACCEL` off; shared-code reachability unverified. |
| [CVE-2026-125238](https://osv.dev/vulnerability/CVE-2026-125238) | Medium 6.8 | `CONFIG_LIBXEVD_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125240](https://osv.dev/vulnerability/CVE-2026-125240) | Medium 6.8 | `CONFIG_LIBSVTJPEGXS_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125242](https://osv.dev/vulnerability/CVE-2026-125242) | Medium 5.7 | `CONFIG_VDPAU` off; shared-code reachability unverified. |
| [CVE-2026-125243](https://osv.dev/vulnerability/CVE-2026-125243) | Medium 4.8 | `CONFIG_JPEGLS_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125245](https://osv.dev/vulnerability/CVE-2026-125245) | Medium 5.7 | `CONFIG_MJPEG_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125246](https://osv.dev/vulnerability/CVE-2026-125246) | Medium 5.7 | Shared code or entry path and reachability unverified. |
| [CVE-2026-125247](https://osv.dev/vulnerability/CVE-2026-125247) | Medium 4.8 | `CONFIG_TIFF_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125252](https://osv.dev/vulnerability/CVE-2026-125252) | Medium 5.7 | `CONFIG_VAAPI` off; shared-code reachability unverified. |
| [CVE-2026-125254](https://osv.dev/vulnerability/CVE-2026-125254) | Medium 6.8 | `CONFIG_VVC_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125255](https://osv.dev/vulnerability/CVE-2026-125255) | Medium 5.8 | `CONFIG_MJPEG_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125258](https://osv.dev/vulnerability/CVE-2026-125258) | Medium 5.7 | Shared code or entry path and reachability unverified. |
| [CVE-2026-125261](https://osv.dev/vulnerability/CVE-2026-125261) | Medium 6.9 | `CONFIG_SGI_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-125263](https://osv.dev/vulnerability/CVE-2026-125263) | Medium 5.7 | `CONFIG_LIBLCEVC_DEC` off; shared-code reachability unverified. |
| [CVE-2026-125264](https://osv.dev/vulnerability/CVE-2026-125264) | Medium 6.8 | `CONFIG_JPEGXL_PARSER` off; shared-code reachability unverified. |
| [CVE-2026-125265](https://osv.dev/vulnerability/CVE-2026-125265) | Medium 5.8 | `CONFIG_NVDEC` off; shared-code reachability unverified. |
| [CVE-2026-125266](https://osv.dev/vulnerability/CVE-2026-125266) | Medium 4.8 | `CONFIG_SANM_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125268](https://osv.dev/vulnerability/CVE-2026-125268) | Medium 4.8 | `CONFIG_CFHD_DECODER` off; shared-code reachability unverified. |
| [CVE-2026-125270](https://osv.dev/vulnerability/CVE-2026-125270) | Medium 5.8 | `CONFIG_V4L2_M2M` off; shared-code reachability unverified. |
| [CVE-2026-135703](https://nvd.nist.gov/vuln/detail/CVE-2026-135703) | Medium 4.8 | `CONFIG_RTSP_DEMUXER`, `CONFIG_SDP_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135704](https://nvd.nist.gov/vuln/detail/CVE-2026-135704) | Medium 4.8 | `CONFIG_MXG_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135705](https://nvd.nist.gov/vuln/detail/CVE-2026-135705) | Medium 6.9 | `CONFIG_RTSP_DEMUXER`, `CONFIG_SDP_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135707](https://nvd.nist.gov/vuln/detail/CVE-2026-135707) | Medium 4.8 | `CONFIG_NISTSPHERE_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135708](https://nvd.nist.gov/vuln/detail/CVE-2026-135708) | Medium 6.8 | `CONFIG_WHIP_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135710](https://nvd.nist.gov/vuln/detail/CVE-2026-135710) | Medium 4.8 | `CONFIG_VMD_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135711](https://nvd.nist.gov/vuln/detail/CVE-2026-135711) | Medium 4.8 | `CONFIG_TTML_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135712](https://nvd.nist.gov/vuln/detail/CVE-2026-135712) | Medium 6.9 | `CONFIG_IMAGE2_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135713](https://nvd.nist.gov/vuln/detail/CVE-2026-135713) | Medium 6.8 | `CONFIG_MMST_PROTOCOL` off; shared-code reachability unverified. |
| [CVE-2026-135714](https://nvd.nist.gov/vuln/detail/CVE-2026-135714) | Medium 4.8 | `CONFIG_RTMP_PROTOCOL` off; shared-code reachability unverified. |
| [CVE-2026-135715](https://nvd.nist.gov/vuln/detail/CVE-2026-135715) | Medium 6.8 | `CONFIG_AVIF_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135716](https://nvd.nist.gov/vuln/detail/CVE-2026-135716) | Medium 6.9 | `CONFIG_NUT_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135717](https://nvd.nist.gov/vuln/detail/CVE-2026-135717) | Low 2.5 | `CONFIG_RTSP_DEMUXER`, `CONFIG_SDP_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135718](https://nvd.nist.gov/vuln/detail/CVE-2026-135718) | Medium 6.8 | `CONFIG_DVDVIDEO_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135719](https://nvd.nist.gov/vuln/detail/CVE-2026-135719) | Low 2.5 | `CONFIG_DXA_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135721](https://nvd.nist.gov/vuln/detail/CVE-2026-135721) | Medium 6.8 | `CONFIG_RTP_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135726](https://nvd.nist.gov/vuln/detail/CVE-2026-135726) | Medium 6.8 | `CONFIG_RTSP_DEMUXER`, `CONFIG_SDP_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135727](https://nvd.nist.gov/vuln/detail/CVE-2026-135727) | Medium 4.8 | `CONFIG_RTSP_DEMUXER`, `CONFIG_SDP_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135728](https://nvd.nist.gov/vuln/detail/CVE-2026-135728) | Medium 5.7 | `CONFIG_DASH_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135729](https://nvd.nist.gov/vuln/detail/CVE-2026-135729) | Medium 4.8 | `CONFIG_WEBM_DASH_MANIFEST_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135730](https://nvd.nist.gov/vuln/detail/CVE-2026-135730) | Medium 4.8 | `CONFIG_VPK_DEMUXER` off; shared-code reachability unverified. |
| [CVE-2026-135731](https://nvd.nist.gov/vuln/detail/CVE-2026-135731) | Medium 6.8 | `CONFIG_RTP_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135732](https://nvd.nist.gov/vuln/detail/CVE-2026-135732) | Medium 6.9 | `CONFIG_MXF_MUXER` off; shared-code reachability unverified. |
| [CVE-2026-135735](https://nvd.nist.gov/vuln/detail/CVE-2026-135735) | Medium 6.9 | `CONFIG_AVFILTER` off; shared-code reachability unverified. |
| [CVE-2026-135741](https://nvd.nist.gov/vuln/detail/CVE-2026-135741) | Medium 6.1 | `CONFIG_AVFILTER` off; shared-code reachability unverified. |
| [CVE-2026-135744](https://nvd.nist.gov/vuln/detail/CVE-2026-135744) | Medium 5.8 | `CONFIG_AVFILTER` off; shared-code reachability unverified. |
| [CVE-2026-135745](https://nvd.nist.gov/vuln/detail/CVE-2026-135745) | Medium 6.9 | `CONFIG_AVFILTER` off; shared-code reachability unverified. |
| [CVE-2026-137908](https://nvd.nist.gov/vuln/detail/CVE-2026-137908) | Medium 5.7 | `CONFIG_LIBSVTAV1_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-137909](https://nvd.nist.gov/vuln/detail/CVE-2026-137909) | Medium 5.7 | `CONFIG_XSUB_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-137910](https://nvd.nist.gov/vuln/detail/CVE-2026-137910) | Medium 5.8 | `CONFIG_PCX_ENCODER` off; shared-code reachability unverified. |
| [CVE-2026-137911](https://nvd.nist.gov/vuln/detail/CVE-2026-137911) | Medium 5.8 | `CONFIG_XWD_ENCODER` off; shared-code reachability unverified. |

## `OpenSSL` findings

For 70 of the 71 OSV matches, the [OpenSSL 3.5 release notes](https://mirror.openssl-library.org/news/openssl-3.5-notes/)
explicitly identify the fix in a release from 3.5.5 through 3.5.10. The
3.5.10 overlay includes those fixes. Reachability in Lux was not assessed
for every API or protocol. Except where noted, the severity below is the
recorded CVSS severity; OpenSSL may rate the same issue differently.

| First release with upstream fix | Severity | Advisory identifiers |
|---|---|---|
| 3.5.5 | Critical 9.8 in NVD; high 8.8 in OSV | [CVE-2025-15467](https://nvd.nist.gov/vuln/detail/CVE-2025-15467) |
| 3.5.5 | High | [CVE-2025-69419](https://osv.dev/vulnerability/CVE-2025-69419), [CVE-2025-69420](https://osv.dev/vulnerability/CVE-2025-69420), [CVE-2025-69421](https://osv.dev/vulnerability/CVE-2025-69421) |
| 3.5.5 | Medium | [CVE-2025-11187](https://osv.dev/vulnerability/CVE-2025-11187), [CVE-2025-15468](https://osv.dev/vulnerability/CVE-2025-15468), [CVE-2025-15469](https://osv.dev/vulnerability/CVE-2025-15469), [CVE-2025-66199](https://osv.dev/vulnerability/CVE-2025-66199), [CVE-2025-68160](https://osv.dev/vulnerability/CVE-2025-68160), [CVE-2025-69418](https://osv.dev/vulnerability/CVE-2025-69418), [CVE-2026-22795](https://osv.dev/vulnerability/CVE-2026-22795), [CVE-2026-22796](https://osv.dev/vulnerability/CVE-2026-22796) |
| 3.5.6 | High | [CVE-2026-2673](https://osv.dev/vulnerability/CVE-2026-2673), [CVE-2026-28387](https://osv.dev/vulnerability/CVE-2026-28387), [CVE-2026-28388](https://osv.dev/vulnerability/CVE-2026-28388), [CVE-2026-28389](https://osv.dev/vulnerability/CVE-2026-28389), [CVE-2026-28390](https://osv.dev/vulnerability/CVE-2026-28390), [CVE-2026-31790](https://osv.dev/vulnerability/CVE-2026-31790) |
| 3.5.6 | Critical 9.8 in NVD; medium 5.8 in OSV | [CVE-2026-31789](https://nvd.nist.gov/vuln/detail/CVE-2026-31789) |
| 3.5.7 | Critical | [CVE-2026-34182](https://osv.dev/vulnerability/CVE-2026-34182) |
| 3.5.7 | High | [CVE-2026-34180](https://osv.dev/vulnerability/CVE-2026-34180), [CVE-2026-34181](https://osv.dev/vulnerability/CVE-2026-34181), [CVE-2026-34183](https://osv.dev/vulnerability/CVE-2026-34183), [CVE-2026-42764](https://osv.dev/vulnerability/CVE-2026-42764), [CVE-2026-45445](https://osv.dev/vulnerability/CVE-2026-45445), [CVE-2026-45447](https://osv.dev/vulnerability/CVE-2026-45447), [CVE-2026-7383](https://osv.dev/vulnerability/CVE-2026-7383), [CVE-2026-9076](https://osv.dev/vulnerability/CVE-2026-9076) |
| 3.5.7 | Medium | [CVE-2026-42766](https://osv.dev/vulnerability/CVE-2026-42766), [CVE-2026-42767](https://osv.dev/vulnerability/CVE-2026-42767), [CVE-2026-42769](https://osv.dev/vulnerability/CVE-2026-42769), [CVE-2026-45446](https://osv.dev/vulnerability/CVE-2026-45446) |
| 3.5.7 | Low | [CVE-2026-42768](https://osv.dev/vulnerability/CVE-2026-42768), [CVE-2026-42770](https://osv.dev/vulnerability/CVE-2026-42770) |
| 3.5.8 | Critical | [CVE-2026-63073](https://osv.dev/vulnerability/CVE-2026-63073), [CVE-2026-75803](https://osv.dev/vulnerability/CVE-2026-75803) |
| 3.5.8 | High | [CVE-2026-14456](https://osv.dev/vulnerability/CVE-2026-14456), [CVE-2026-14457](https://osv.dev/vulnerability/CVE-2026-14457), [CVE-2026-18798](https://osv.dev/vulnerability/CVE-2026-18798), [CVE-2026-54874](https://osv.dev/vulnerability/CVE-2026-54874), [CVE-2026-63072](https://osv.dev/vulnerability/CVE-2026-63072), [CVE-2026-63075](https://osv.dev/vulnerability/CVE-2026-63075), [CVE-2026-63076](https://osv.dev/vulnerability/CVE-2026-63076) |
| 3.5.8 | Medium | [CVE-2026-63074](https://osv.dev/vulnerability/CVE-2026-63074) |
| 3.5.9 | High | [CVE-2026-54873](https://osv.dev/vulnerability/CVE-2026-54873), [CVE-2026-72897](https://osv.dev/vulnerability/CVE-2026-72897), [CVE-2026-84782](https://osv.dev/vulnerability/CVE-2026-84782), [CVE-2026-84784](https://osv.dev/vulnerability/CVE-2026-84784) |
| 3.5.9 | Medium | [CVE-2026-35189](https://osv.dev/vulnerability/CVE-2026-35189), [CVE-2026-42772](https://osv.dev/vulnerability/CVE-2026-42772), [CVE-2026-75804](https://osv.dev/vulnerability/CVE-2026-75804), [CVE-2026-75805](https://osv.dev/vulnerability/CVE-2026-75805), [CVE-2026-75806](https://osv.dev/vulnerability/CVE-2026-75806) |
| 3.5.9 | Low | [CVE-2026-35191](https://osv.dev/vulnerability/CVE-2026-35191), [CVE-2026-54872](https://osv.dev/vulnerability/CVE-2026-54872), [CVE-2026-54875](https://osv.dev/vulnerability/CVE-2026-54875), [CVE-2026-77696](https://osv.dev/vulnerability/CVE-2026-77696) |
| 3.5.10 | High | [CVE-2026-107493](https://osv.dev/vulnerability/CVE-2026-107493), [CVE-2026-107494](https://osv.dev/vulnerability/CVE-2026-107494), [CVE-2026-107496](https://osv.dev/vulnerability/CVE-2026-107496), [CVE-2026-121482](https://osv.dev/vulnerability/CVE-2026-121482), [CVE-2026-124709](https://osv.dev/vulnerability/CVE-2026-124709), [CVE-2026-84786](https://osv.dev/vulnerability/CVE-2026-84786), [CVE-2026-88823](https://osv.dev/vulnerability/CVE-2026-88823), [CVE-2026-95691](https://osv.dev/vulnerability/CVE-2026-95691), [CVE-2026-95692](https://osv.dev/vulnerability/CVE-2026-95692) |
| 3.5.10 | Medium | [CVE-2026-35190](https://osv.dev/vulnerability/CVE-2026-35190), [CVE-2026-84785](https://osv.dev/vulnerability/CVE-2026-84785), [CVE-2026-88822](https://osv.dev/vulnerability/CVE-2026-88822) |
| 3.5.10 | Low, vendor rating; no published CVSS | [CVE-2026-120666](https://osv.dev/vulnerability/CVE-2026-120666) |

The disposition of [CVE-2026-95690](https://osv.dev/vulnerability/CVE-2026-95690)
is unresolved. Its recorded CVSS score is 5.3, medium. It concerns DTLS
handshake reassembly. OSV associates the 3.5.10 tag commit with a fix, but
the release notes do not list this CVE. The [backport request](https://github.com/openssl/openssl/pull/33729),
which names the 3.5 branch, was open when checked on 5 December 2026. Do
not infer a fix from the tag mapping; confirm the backport.

The locally rebuilt arm64 macOS release and debug configuration dumps list
`no-dtls`, `no-dtls1-method`, and `no-dtls1_2-method`. Their generated
headers and the installed header define the corresponding `OPENSSL_NO_*`
macros. In the release archive, a local probe using the retained generic
`DTLS_client_method` and `DTLS_server_method` symbols could create contexts,
but both handshake attempts failed with `no protocols available`. Generic
DTLS methods and internal DTLS symbols still exist in both archives; the
flags do not prove all DTLS code was removed. The probe did not exercise a
crafted network handshake, the debug archive, or other triplets. The
[upstream advisory](https://osv.dev/vulnerability/CVE-2026-95690) says only
DTLS endpoints reach the reassembly issue, so this is mitigation evidence
for the tested release configuration, not proof of an upstream fix or a
cross-triplet waiver. The committed [overlay](../cmake/ports/openssl/portfile.cmake)
disables DTLS but does not apply the upstream CVE patch. The arm64 macOS debug
configure, build, and CTest passed with 2,452 tests; release and debug macro
compile checks passed. Verify the mitigation in each deployed configuration.

## Further native scan matches

The macOS arm64 provenance scan matched the following sources by Git commit.
A source-tree match does not establish that the affected component is built,
shipped, or reachable. The Git submodule commits below are the observed
identifiers, not inferred release versions. The scan still reports these
submodule matches; the observations below are not scanner exemptions.

### `HarfBuzz` 14.6.0

Both findings concern the experimental Wasm shaper. The old 14.6.0 scan
matched the first finding; the second was identified separately. The
[15.2.0 overlay](../cmake/ports/harfbuzz/portfile.cmake) supersedes that
version. GitHub compares show 15.2.0 includes both
[first](https://github.com/harfbuzz/harfbuzz/compare/5e821de8256d01780566b5c8ab7886fae4c93da8...15.2.0)
and [second](https://github.com/harfbuzz/harfbuzz/compare/a71aa86c2bac114fafb6b47f8da02024ecb44fa6...15.2.0)
fix commits. An OSV commit query for
`ed51d202cfd0c29372d3ee056eb0dc715688a410` returned no matches when checked;
this is not a full native rescan or proof against all advisories.

The arm64 macOS 15.2.0 release and debug generated headers have
`HB_HAS_WASM` undefined. The [manifest](../vcpkg.json) disables default
HarfBuzz features, but that alone does not establish other configurations.
The arm64 macOS debug build and CTest passed; other triplets need verification.

| Advisory | Severity | Fix and action |
|---|---|---|
| [CVE-2026-113679](https://osv.dev/vulnerability/CVE-2026-113679) | High 7.3, CVSS 4 | Out-of-bounds write; [fix commit](https://github.com/harfbuzz/harfbuzz/commit/5e821de8256d01780566b5c8ab7886fae4c93da8) included in 15.2.0. |
| [CVE-2026-113680](https://osv.dev/vulnerability/CVE-2026-113680) | Medium 6.8, CVSS 4 | Null dereference; [fix commit](https://github.com/harfbuzz/harfbuzz/commit/a71aa86c2bac114fafb6b47f8da02024ecb44fa6) included in 15.2.0. |

### `OpenSSL` external-test submodules

The [OpenSSL 3.5.10 source tree](https://github.com/openssl/openssl/tree/openssl-3.5.10)
records `cloudflare-quiche` at `7ab6a55cfe471267d61e4d28ba43d41defcd87e0`
and `pyca-cryptography` at `7e33b0e7739d633c77b8c478620167f693ed13f4`;
their paths are listed in [`.gitmodules`](https://github.com/openssl/openssl/blob/openssl-3.5.10/.gitmodules).
The [quiche recipe](https://github.com/openssl/openssl/blob/openssl-3.5.10/test/recipes/95-test_external_cf_quiche.t)
and its [build script](https://github.com/openssl/openssl/blob/openssl-3.5.10/test/recipes/95-test_external_cf_quiche_data/quiche-build.sh),
and the [pyca recipe](https://github.com/openssl/openssl/blob/openssl-3.5.10/test/recipes/95-test_external_pyca.t),
use these submodules for [external tests](https://github.com/openssl/openssl/blob/openssl-3.5.10/test/README-external.md).
The [overlay](../cmake/ports/openssl/portfile.cmake) downloads a
checksum-pinned source archive without the submodule sources and sets
`no-tests`. The inspected arm64 macOS release and debug configurations also
disable tests and external tests, and the installed package lists neither
quiche nor cryptography. OpenSSL's own QUIC is enabled; that does not make
it quiche. These submodules are not built or shipped by the inspected port
configuration. Other triplets and downstream builds still need verification
before a cross-platform exclusion.

If either submodule is built or shipped, investigate the matching commit and
update the parent pin or apply a verified upstream fix. Fixed versions below
are advisory guidance, not a claim that the pinned commit includes a fix.

| Advisory | Severity | Affected behaviour and upstream remediation |
|---|---|---|
| [CVE-2025-4820](https://osv.dev/vulnerability/CVE-2025-4820) | Medium 5.3 | quiche optimistic ACKs inflate congestion windows; the pinned source reports 0.18.0 and the fix is in 0.24.4. |
| [CVE-2025-4821](https://osv.dev/vulnerability/CVE-2025-4821) | High 7.5, CVSS 3.1 | quiche congestion-window growth; fixed in quiche 0.24.4. |
| [CVE-2026-12708](https://osv.dev/vulnerability/CVE-2026-12708) | High 8.7, CVSS 4 | tokio-quiche HTTP/3 datagram state exhaustion; fixed in tokio-quiche 0.23.0. Disabling datagrams is an upstream mitigation. Core quiche without this tokio-quiche path is not the affected component. |
| [CVE-2023-23931](https://osv.dev/vulnerability/CVE-2023-23931) | Medium 4.8 OSV; medium 6.5 NVD | `Cipher.update_into` can mutate immutable buffers; the pinned source reports 39.0.0.dev1 and the fix is in 39.0.1. |
| [CVE-2023-49083](https://osv.dev/vulnerability/CVE-2023-49083) | High 7.5 NVD; medium 5.9 CVE record, CVSS 3.1 | PKCS7 certificate loading crash; fixed in cryptography 41.0.6. Alias of PYSEC-2023-254. |
| [PYSEC-2023-254](https://osv.dev/vulnerability/PYSEC-2023-254) | High 7.5, CVSS 3.1 | Same finding and fix as CVE-2023-49083; the two records have different CVSS vectors. |
| [CVE-2023-50782](https://osv.dev/vulnerability/CVE-2023-50782) | High 7.5, CVSS 3.1 | RSA decryption timing oracle; fixed in cryptography 42.0.0. |
| [CVE-2024-26130](https://osv.dev/vulnerability/CVE-2024-26130) | High 7.5, CVSS 3.1 | PKCS12 serialisation crash; fixed in cryptography 42.0.4. Alias of PYSEC-2024-225. |
| [PYSEC-2024-225](https://osv.dev/vulnerability/PYSEC-2024-225) | High 7.5, CVSS 3.1 | Same finding and fix as CVE-2024-26130. |
| [CVE-2026-26007](https://osv.dev/vulnerability/CVE-2026-26007) | High 8.2, CVSS 4 | Missing subgroup validation for SECT curves; fixed in cryptography 46.0.5. |
| [CVE-2026-69248](https://osv.dev/vulnerability/CVE-2026-69248) | Medium 6.9 NVD | Wildcard DNS name-constraint validation. The OSV Git range matches the pinned 39.0.0.dev1 source, but the [upstream advisory](https://github.com/pyca/cryptography/security/advisories/GHSA-m2h6-j472-rp4c) specifies 45.0.0 to 48.0.0, fixed in 49.0.0. Applicability to the pin remains unresolved. |

### `nghttp2` mruby submodule

The [nghttp2 1.70.0 source tree](https://github.com/nghttp2/nghttp2/tree/v1.70.0/third-party)
records `third-party/mruby` at `831da26b9021de0369d17b71b5667e2941a1a32d`.
The [pinned vcpkg recipe](https://github.com/microsoft/vcpkg/blob/9a5dfef5d1a0438a7d24856a85bd60f309d355e9/ports/nghttp2/portfile.cmake)
sets library-only and disables testing. In the inspected x64 macOS release
configuration, `ENABLE_LIB_ONLY` is on, `ENABLE_APP` and `BUILD_TESTING` are
off, `WITH_MRUBY` is off, and `HAVE_MRUBY` is undefined. Upstream
[CMake configuration](https://github.com/nghttp2/nghttp2/blob/v1.70.0/CMakeLists.txt)
turns applications and examples off in library-only mode and sets
`HAVE_MRUBY` to zero when third-party app components are off;
the [app build](https://github.com/nghttp2/nghttp2/blob/v1.70.0/src/CMakeLists.txt)
links mruby conditionally. The same recipe is selected for arm64, but its
actual generated configuration was unavailable. Verify that configuration,
other triplets before drawing a broader conclusion. The inspected arm64 macOS
installed nghttp2 package does not list mruby; the same library-only recipe
and disabled tests apply to the pinned port on other triplets.

All four OSS-Fuzz matches have unknown severity in OSV and remain fail-closed
scan findings. If mruby is built or shipped, investigate the relevant source
and update the parent pin or apply verified fixes. For the first three records
OSV does not provide a fixed commit; do not assume one.

| Advisory | Severity | Finding and upstream fix evidence |
|---|---|---|
| [OSV-2022-599](https://osv.dev/vulnerability/OSV-2022-599) | Unknown | Uninitialized value in `mrb_bint_as_int`; no fixed commit recorded. |
| [OSV-2022-652](https://osv.dev/vulnerability/OSV-2022-652) | Unknown | Uninitialized value in `udiv`; no fixed commit recorded. |
| [OSV-2022-679](https://osv.dev/vulnerability/OSV-2022-679) | Unknown | Heap-buffer-overflow in `udiv`; no fixed commit recorded. |
| [OSV-2026-1220](https://osv.dev/vulnerability/OSV-2026-1220) | Unknown | Uninitialized value in `str_escape`; OSV records [fix commit](https://github.com/mruby/mruby/commit/cafbd6691d971b110dcaedf64b37833d7a4f34cf), but a fixed release was not verified. |

## ALSA

The [scheduled Linux scan](https://github.com/LuisAhumadaMartens/lux/actions/runs/48937110530/artifacts/16604013895)
matched three advisories against `a7babcb8e6361719bf18fa96f11354d125447500`, the commit tagged `v1.2.16.1`.
The desktop SDL dependency now uses [ALSA prerelease `1.2.17pre1`](../cmake/ports/alsa/portfile.cmake).
The [upstream history from the tag to the pin](https://github.com/alsa-project/alsa-lib/compare/v1.2.16.1...36c34b261b80be2d97bc885fe8ad3894abd22337)
includes all three fixes and both corrections for sparse PCM bindings.

| Advisory | Upstream fix |
|---|---|
| [CVE-2026-90781](https://osv.dev/vulnerability/CVE-2026-90781) | [Correct the control element name length check](https://github.com/alsa-project/alsa-lib/commit/f84cd4ced7b36fddb8e4ee24404cf7c091d27020). |
| [CVE-2026-96674](https://osv.dev/vulnerability/CVE-2026-96674) | [Correct the size checks in the topology control decoders](https://github.com/alsa-project/alsa-lib/commit/f8253a68baf9a5f57cdff1cd178920d13e5beb2b). |
| [CVE-2026-96675](https://osv.dev/vulnerability/CVE-2026-96675) | [Validate PCM binding indices](https://github.com/alsa-project/alsa-lib/commit/81c4a89eb445f8e991ca80ab55b5649530c0aacd), then [restore sparse bindings](https://github.com/alsa-project/alsa-lib/commit/edffc5f7d5ac4a58896014ab430491ff2b080849) and [handle unmapped channels](https://github.com/alsa-project/alsa-lib/commit/36c34b261b80be2d97bc885fe8ad3894abd22337). |

On 12 December 2026, querying [OSV by commit](https://google.github.io/osv.dev/post-v1-query/)
returned all three advisories for the release tag's commit and zero advisories for
`36c34b261b80be2d97bc885fe8ad3894abd22337`. OSV-Scanner 2.7.1 also reported zero
findings for the source recovered from the installed Linux package's SPDX inventory.
OSV records a fixed commit for CVE-2026-90781. Its ranges for CVE-2026-96674 and
CVE-2026-96675 end at the last affected tag. The upstream commits above identify
the fixes within the subsequent development history.

The [Linux x64 build](https://github.com/LuisAhumadaMartens/lux/actions/runs/48992281225/job/150689570682)
applied both overlay patches and built ALSA in debug and release configurations.
Its [installed licence inventory](https://github.com/LuisAhumadaMartens/lux/actions/runs/48992281225/artifacts/16624393120)
records `1.2.17pre1` as a dynamic desktop dependency under `LGPL-2.1-or-later`.

## Other dependency findings fixed by the resolved versions

The Linux TSan inventory also reported [OSV-2025-447](https://osv.dev/vulnerability/OSV-2025-447)
against the SPIRV-Tools commit in DXC v1.9.2602.24. The
[DXC v1.10.2611 overlay](../cmake/ports/directx-dxc/portfile.cmake) selects a
release whose SPIRV-Tools commit `340b4c41f92610d914abbf3754ba2354856a580f`
returned no match in an exact-commit OSV query. The advisory provides no fix
commit. The same DXC compiler flags produced byte-identical SPIR-V for the four
checked-in shaders with both compiler releases.

These advisories matched earlier versions of dependencies that are not part of
the FFmpeg and OpenSSL overlays. Each is closed by the version now resolved on
`main`, checked against the upstream fix rather than inferred from a database
range. The advisory databases, not the table, remain the authority for the
affected ranges.

| Dependency | Resolved version | Advisory | Fix evidence |
|---|---|---|---|
| ALSA | 1.2.17pre1 | [CVE-2026-56109](https://osv.dev/vulnerability/CVE-2026-56109) | The [upstream fix](https://github.com/alsa-project/alsa-lib/commit/536dd6f8affdf5197c12a63a71c92a70b2833cc0) precedes `v1.2.16.1` and the [pinned revision](#alsa). |
| FreeType | 2.15.0 | [CVE-2026-50811](https://osv.dev/vulnerability/CVE-2026-50811) | The [fix commit](https://github.com/freetype/freetype/commit/5a280ecde6f324de0d226261036e736e0cb49a71) is an ancestor of `VER-2-15-0` according to a GitHub compare. |
| FreeType | 2.15.0 | [CVE-2026-95512](https://osv.dev/vulnerability/CVE-2026-95512) | The [fix commit](https://github.com/freetype/freetype/commit/f3ca71c9900fe860849b3163a6e2c1e765b291d9) is an ancestor of `VER-2-15-0` according to a GitHub compare. |
| zlib | 1.4 | [CVE-2026-85091](https://osv.dev/vulnerability/CVE-2026-85091) | The [fix commit](https://github.com/madler/zlib/commit/df84af25dc1942490e1d1c899a07619152a46148) is an ancestor of `v1.4` according to a GitHub compare. |
| curl | 8.24.0 | [CVE-2026-92392](https://curl.se/docs/CVE-2026-92392.html) | The curl advisory lists 8.12.0 to 8.22.0 as affected and 8.23.0 and later as not affected; the overlay port is 8.24.0. |
| curl | 8.24.0 | [CVE-2026-111480](https://osv.dev/vulnerability/CURL-CVE-2026-111480), [CVE-2026-111481](https://osv.dev/vulnerability/CURL-CVE-2026-111481), [CVE-2026-111482](https://osv.dev/vulnerability/CURL-CVE-2026-111482), [CVE-2026-111483](https://osv.dev/vulnerability/CURL-CVE-2026-111483), [CVE-2026-111484](https://osv.dev/vulnerability/CURL-CVE-2026-111484), [CVE-2026-111878](https://osv.dev/vulnerability/CURL-CVE-2026-111878), [CVE-2026-111950](https://osv.dev/vulnerability/CURL-CVE-2026-111950), [CVE-2026-111951](https://osv.dev/vulnerability/CURL-CVE-2026-111951), [CVE-2026-111952](https://osv.dev/vulnerability/CURL-CVE-2026-111952), [CVE-2026-111953](https://osv.dev/vulnerability/CURL-CVE-2026-111953), [CVE-2026-111954](https://osv.dev/vulnerability/CURL-CVE-2026-111954), [CVE-2026-115528](https://osv.dev/vulnerability/CURL-CVE-2026-115528), [CVE-2026-115529](https://osv.dev/vulnerability/CURL-CVE-2026-115529), [CVE-2026-124332](https://osv.dev/vulnerability/CURL-CVE-2026-124332), [CVE-2026-124333](https://osv.dev/vulnerability/CURL-CVE-2026-124333), [CVE-2026-124334](https://osv.dev/vulnerability/CURL-CVE-2026-124334), [CVE-2026-124335](https://osv.dev/vulnerability/CURL-CVE-2026-124335), [CVE-2026-125700](https://osv.dev/vulnerability/CURL-CVE-2026-125700), [CVE-2026-125701](https://osv.dev/vulnerability/CURL-CVE-2026-125701) | The OSV records for all 19 list 8.24.0 as the fixed release and 8.23.0 as affected, and the curl 8.24.0 release of 9 December 2026 carries the fixes. The overlay port replaces the baseline 8.23.0 recipe. |
| dav1d | 1.5.4 | [CVE-2024-1580](https://osv.dev/vulnerability/CVE-2024-1580) | The advisory recommends upgrading past 1.4.0; the vcpkg baseline port is 1.5.4. |
| nghttp2 | 1.70.0 | [CVE-2026-27135](https://osv.dev/vulnerability/CVE-2026-27135) | The GitHub advisory GHSA-6933-cjhr-5qg6 lists 1.68.1 as the patched release and 1.68.0 as the last affected one; the vcpkg baseline port is 1.70.0. Upstream tags diverge from the fix commits, so the release number is the evidence. |
| Astro | 7.4.7 | [CVE-2026-126361](https://osv.dev/vulnerability/CVE-2026-126361), [CVE-2026-126364](https://osv.dev/vulnerability/CVE-2026-126364) | `tools/site/pnpm-lock.yaml` resolves `astro@7.4.7` after #617. |
| DOMPurify | 3.5.1 | [CVE-2026-140391](https://osv.dev/vulnerability/CVE-2026-140391), [CVE-2026-144292](https://osv.dev/vulnerability/CVE-2026-144292) | `tools/site/pnpm-lock.yaml` resolves `dompurify@3.5.1` after #617. |

Other advisories matched on those dependencies in the same scans were not
individually reviewed. The rows for curl, dav1d and nghttp2 record only the
advisories listed in the table, so the review of their full advisory history
remains open.

## Outstanding coverage

- Other triplets and downstream builds need their own component and
  reachability assessment. The host tool contains only `bin2c`, but a
  repository-level advisory match alone does not establish host-tool exposure.
- Shared-code reachability and many 9.1 fixes listed here remain unverified.
  Six remaining FFmpeg findings lack even a local component observation.
  No empty OSV result establishes that every advisory is fixed.
- CVE-2026-95690 and the CVE-2026-69248 range conflict remain open; the
  mitigation and other unresolved findings need the additional evidence
  described above.
- This review does not cover every native dependency. The preceding submodule
  matches remain scan findings; build inclusion, reachability, and fixes need
  verification within the stated configuration boundaries.
- Runtime deployment, release packaging, and source-delivery obligations are
  separate from this advisory review.
