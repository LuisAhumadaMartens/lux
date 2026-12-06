# Android binary alignment checks

Android applications must support 16 KiB memory pages. The Android package build is not yet available; until it
is, the standalone checker can verify native libraries in an AAR:

```sh
python3 tools/android/check_elf_alignment.py path/to/package.aar
```

The checker rejects an archive without native libraries and checks every packaged `.so` file. It validates the
ELF load-segment alignment and the congruence of segment offsets and virtual addresses. This check is only one
part of 16 KiB compatibility: the future Android build must also link with a 16 KiB maximum page size, verify
the packaging and loading of the native libraries, and exercise an AAR consumer on Android.
