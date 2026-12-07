import argparse
import struct
import sys
import zipfile
import zlib


PAGE_SIZE = 16384
PT_LOAD = 1
PN_XNUM = 0xFFFF


class ElfError(ValueError):
    pass


def check_elf(data):
    if len(data) < 16:
        raise ElfError("truncated ELF identification")
    if data[:4] != b"\x7fELF":
        raise ElfError("not an ELF file")
    elf_class, encoding, ident_version = data[4:7]
    if elf_class not in (1, 2):
        raise ElfError(f"unsupported ELF class {elf_class}")
    if encoding not in (1, 2):
        raise ElfError(f"unsupported ELF byte order {encoding}")
    if ident_version != 1:
        raise ElfError(f"invalid ELF identification version {ident_version}")

    endian = "<" if encoding == 1 else ">"
    header_format = endian + ("HHIIIIIHHHHHH" if elf_class == 1 else "HHIQQQIHHHHHH")
    program_format = endian + ("IIIIIIII" if elf_class == 1 else "IIQQQQQQ")
    header_size = 16 + struct.calcsize(header_format)
    program_size = struct.calcsize(program_format)
    if len(data) < header_size:
        raise ElfError("truncated ELF header")
    header = struct.unpack_from(header_format, data, 16)
    elf_type, version, phoff, shoff = header[0], header[2], header[4], header[5]
    ehsize, phentsize, phnum, shentsize = header[7:11]
    if elf_type != 3:
        raise ElfError(f"not an ELF shared object (type {elf_type})")
    if version != 1:
        raise ElfError(f"invalid ELF version {version}")
    if ehsize != header_size:
        raise ElfError("invalid ELF header size")

    if phnum == PN_XNUM:
        section_size = 40 if elf_class == 1 else 64
        info_offset = 28 if elf_class == 1 else 44
        if not shoff or shentsize < section_size or shoff + shentsize > len(data):
            raise ElfError("invalid section header for extended program header count")
        phnum = struct.unpack_from(endian + "I", data, shoff + info_offset)[0]

    if phnum and (phoff < ehsize or phentsize != program_size):
        raise ElfError("invalid program header table")
    if phnum and phoff + phentsize * phnum > len(data):
        raise ElfError("truncated program header table")

    errors = []
    load_count = 0
    for index in range(phnum):
        program = struct.unpack_from(program_format, data, phoff + index * phentsize)
        if program[0] != PT_LOAD:
            continue
        load_count += 1
        if elf_class == 1:
            offset, address, filesz, memsz, alignment = (
                program[1], program[2], program[4], program[5], program[7]
            )
        else:
            offset, address, filesz, memsz, alignment = (
                program[2], program[3], program[5], program[6], program[7]
            )
        if filesz > memsz or offset + filesz > len(data):
            raise ElfError(f"PT_LOAD {index} has invalid file or memory size")
        if alignment < PAGE_SIZE:
            errors.append(f"PT_LOAD {index} alignment {alignment} is less than {PAGE_SIZE}")
        elif alignment & (alignment - 1):
            errors.append(f"PT_LOAD {index} alignment {alignment} is not a power of two")
        if alignment > 1 and offset % alignment != address % alignment:
            errors.append(
                f"PT_LOAD {index} offset {offset:#x} and virtual address {address:#x} "
                f"are not congruent modulo {alignment}"
            )
    if not load_count:
        raise ElfError("no PT_LOAD segments")
    return errors


def check_aar(path, out=sys.stdout, err=sys.stderr):
    try:
        with zipfile.ZipFile(path) as archive:
            libraries = [
                entry for entry in archive.infolist()
                if not entry.is_dir() and entry.filename.endswith(".so")
            ]
            if not libraries:
                print(f"{path}: no .so libraries found", file=err)
                return False
            passed = True
            for entry in libraries:
                try:
                    errors = check_elf(archive.read(entry))
                except (ElfError, OSError, EOFError, RuntimeError, NotImplementedError,
                        zipfile.BadZipFile, zlib.error) as exc:
                    errors = [str(exc)]
                if errors:
                    passed = False
                    for error in errors:
                        print(f"{entry.filename}: {error}", file=err)
                else:
                    print(f"{entry.filename}: OK", file=out)
            return passed
    except (OSError, EOFError, zipfile.BadZipFile) as exc:
        print(f"{path}: cannot read AAR: {exc}", file=err)
        return False


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Verify 16 KiB ELF PT_LOAD alignment for every .so in an AAR."
    )
    parser.add_argument("aar", help="path to the AAR archive")
    args = parser.parse_args(argv)
    return 0 if check_aar(args.aar) else 1


if __name__ == "__main__":
    sys.exit(main())
