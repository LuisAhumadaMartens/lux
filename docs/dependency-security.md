# Dependency security

Lux uses third-party software to build and to process untrusted media and network
input. Dependency review includes build-time tools as well as shipped libraries.
Version and licence information must come from the resolved dependencies, not
only the top-level manifests: platform features and host tools can change the
dependency graph.

## Inventory and scans

The dependency scan workflow runs on a schedule, on changes to its dependency
inputs, and on matching pull requests labelled `full-ci`.
It downloads a version-pinned OSV-Scanner binary and verifies its checksum before
use. The workflow retains its CycloneDX inventory and raw scan results as an
artefact. Scan errors and high, critical, or unscored findings fail the job.

The lockfile scan covers the design npm lockfile, the site pnpm lockfile, and
the CI Python requirements. The registry-backed licence inventory retains
its evidence and an enriched CycloneDX file; missing or inconsistent metadata
fails the job rather than implying a known licence. A separate coverage job
inventories action pins, selected tool versions, and the Swift manifest, and
attempts an OSV scan of action commits and three tools. It reports incomplete
coverage as a failure. The native job installs the macOS arm64 desktop and
test dependencies, checks source archives against the vcpkg SPDX checksums,
and scans verified upstream commits. It fails on unresolved provenance as well
as findings. For the vcpkg Make helper, the scan checks the GNU release
archive against the recipe checksum. It matches the two installed wrappers
and the triplet discovery script to pinned Automake and GNU config commits.
For immutable GitHub release assets, it checks both the recipe checksum and the
publisher's asset digest before scanning the release tag's commit.

On pushes, schedules and manual runs, a separate authenticated GHSA audit
reports version-range matches for supported action and tool mappings. Action
versions are inferred from currently matching tags, not proved by the commit
alone; unmapped commits and unsupported ranges remain unassessed. The audit
reports findings and gaps rather than gating on severity. Emscripten and
Doxygen have no supported GHSA ecosystem mapping; LLVM, Kotlin, Google style,
Node.js and Java inventory entries are also not mapped by this audit. Consult
the audit artefact and other advisory sources; this is not complete coverage.

The cross-triplet jobs install the core Apple iOS and tvOS device and simulator
slices, Linux x64 desktop with tests, Windows x64 clang-cl with tests, and both
WASM variants with tests. An extended matrix runs weekly, on dependency-input
pushes, manual runs and `full-ci` pull requests. It adds macOS x64 desktop with
patent-free FFmpeg, macOS arm64 ASan desktop, Linux arm64 desktop, Linux x64
ASan decoder fuzzing, Linux x64 TSan desktop and Windows x64 desktop. Desktop
and fuzz configurations also enable tests.
Each records a vcpkg dry-run plan, compares its package versions with the
installed target and host closure and its selected port features with status,
inventories the installed SPDX metadata,
and attempts to verify and scan upstream commits. The plan is not evidence of
installed source or licences, and unsupported or unverifiable source remains
unscanned. Git commit scan inputs are deduplicated within each installed
closure, but independently installed triplets are not presumed to have the
same sources or licences. Ordinary pull requests do not run these jobs.
Pull request provenance checks use unauthenticated APIs and can fail visibly
on rate limits. Not every feature combination or host/target pairing is covered:
for example, Windows clang desktop, Linux x64 non-sanitised decoder fuzzing and
Linux patent-free desktop are not scanned. Review the gaps separately; the
inventory is not a complete project SBOM.

The WebAssembly workflow pins the Emscripten SDK manager to a release commit
and verifies its archive checksum. Update both manager pins when changing the
SDK version in `cmake/emsdk-version.txt`.

To inspect an existing native build, run
`python3 tools/ci/dependency_inventory.py --swift <swift-dump.json> --installed build/debug/vcpkg_installed --output <inventory.json>`.
Generate the Swift dump using
`swift package --package-path tools/apple/swiftpm-consumer dump-package`.
The inventory reports native versions and licences from the installed vcpkg
status and SPDX files; one build does not cover every triplet.

Dependabot has no Swift entry. The consumer package declares no external
dependencies and its binary target is built in CI, so Dependabot cannot resolve
the package and the update job fails.

## Review

Check advisory aliases and fixed version ranges against the exact resolved
version. Consult OSV, GitHub advisories, and the National Vulnerability
Database; an absence of results in one database does not establish that a
dependency is unaffected. Review severity and whether the vulnerable code is
present and reachable in the relevant build. Prefer upgrading to a fixed version
and validating the supported configurations over suppressing a finding.

Record the evidence and scope of each exception against a specific advisory and
dependency version. An exception is not a permanent
allow-list: review it when the dependency, build configuration, or advisory
changes, and remove it when it no longer applies. Do not treat an unverified
finding as not affected.

## Exemptions

The scan reads `tools/ci/dependency_exemptions.json`. Each entry specifies the
ecosystem, package name, exact version, advisory ID, reason, and expiry date.
The reason must describe the evidence for the decision. Expired, duplicate, or
malformed entries fail the scan. Use the ID reported by the scanner and review
exceptions in the same way as other security-sensitive changes.
The native commit scan instead uses `tools/ci/dependency_native_exemptions.json`.
Entries must identify the upstream commit, advisory, port, installed version,
triplet and exact feature set, with a reason, evidence and expiry. The same
source commit can be used by different ports and configurations; a finding is
exempt only when every applicable use is covered.
