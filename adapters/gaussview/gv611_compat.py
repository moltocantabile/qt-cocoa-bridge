"""Prepare the shipped GaussView 6.1.1 executable for the direct launcher."""

import struct


_LOAD = struct.Struct("<IIQQQQQQ")


def prepare_viewer(source, output):
    image = bytearray(source.read_bytes())
    header = bytes.fromhex("7f 45 4c 46 02 01 01")
    if len(image) < 64 or not image.startswith(header):
        raise ValueError("Expected a little-endian ELF64 GaussView executable")
    kind, machine = struct.unpack_from("<HH", image, 16)
    table = struct.unpack_from("<Q", image, 32)[0]
    entry_size, count = struct.unpack_from("<HH", image, 54)
    if (kind, machine) != (2, 62) or entry_size != _LOAD.size or table + count * entry_size > len(image):
        raise ValueError("Unexpected GaussView executable layout")
    segments = [(offset, _LOAD.unpack_from(image, offset))
                for offset in range(table, table + count * entry_size, entry_size)
                if struct.unpack_from("<I", image, offset)[0] == 1]
    if len(segments) != 2:
        raise ValueError("Unexpected GaussView load segments")
    load_header, executable = segments[0]
    _, flags, start, base, _, file_size, memory_size, _ = executable
    data_start = segments[1][1][2]
    if (flags, start, base, file_size, memory_size, data_start) != (5, 0, 0x400000, 0x7c0903, 0x7c0903, 0x7c1000):
        raise ValueError("GaussView executable differs from the supported 6.1.1 image")

    # CGLViewWidget tears down its owned state first. If its shared display
    # data has already been destroyed, the subsequent flag test must behave
    # as a clear flag. The existing non-null cleanup and epilogue stay intact.
    site = 0x88e206 - base
    expected = bytes.fromhex(
        "4c 89 ef e8 c5 fd ff ff 84 c0 75 10 49 8b bd b0 03 00 00 "
        "80 bf 88 00 00 00 00 75 10 5b 5d 41 5c 4c 89 ef 41 5d 41 5e "
        "e9 81 1c 1b 00 c6 87 88 00 00 00 00 e8 25 90 fe ff eb e2"
    )
    begin = 0x88e1f3 - base
    if image[begin:begin + len(expected)] != expected:
        raise ValueError("GaussView 6.1.1 teardown instructions differ from the supported image")
    # test rdi,rdi; jz return; cmpb $0,0x88(rdi); return.
    # The leaf helper supplies ZF to the original branch at 0x88e20d.
    stub = bytes.fromhex("48 85 ff 74 07 80 bf 88 00 00 00 00 c3")
    stub_offset = (file_size + 15) & ~15
    end = stub_offset + len(stub)
    if end > min(data_start, len(image)) or any(image[file_size:end]):
        raise ValueError("GaussView executable padding is unavailable")
    image[stub_offset:end] = stub
    struct.pack_into("<QQ", image, load_header + 32, end, end)
    image[site:site + 7] = b"\xe8" + struct.pack("<i", stub_offset - (site + 5)) + b"\x90\x90"
    output.write_bytes(image)
    output.chmod(0o700)
