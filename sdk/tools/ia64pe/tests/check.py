# SPDX-License-Identifier: GPL-2.0-or-later

import struct
import sys
from pathlib import Path


def verify(path, subsystem, dll, exports=None, kernel=False):
    path = Path(path)
    raw = path.read_bytes()

    def read(fmt, offset):
        return struct.unpack_from('<' + fmt, raw, offset)

    assert raw[:2] == b'MZ'
    (pe,) = read('I', 60)
    assert raw[pe : pe + 4] == b'PE\0\0'
    machine, count, _, _, _, size, flags = read('HHIIIHH', pe + 4)
    assert machine == 0x200 and size == 240 and bool(flags & 0x2000) == dll
    opt = pe + 24
    assert read('H', opt) == (0x20B,) and read('H', opt + 68) == (subsystem,)
    entry, _, base, section_align, file_align = read('IIQII', opt + 16)
    assert (kernel or base > 0xFFFFFFFF) and not base % 65536
    assert section_align >= 8192 and file_align == 512
    image_size, headers, checksum = read('III', opt + 56)
    total = sum(x[0] for x in struct.iter_unpack('<H', raw)) - (checksum & 65535) - (checksum >> 16)
    while total > 65535:
        total = (total >> 16) + (total & 65535)
    assert checksum == total + len(raw)
    image = bytearray(image_size)
    end = headers
    sections = {}
    flags = {}
    for i in range(count):
        name, size, rva, length, pos, attrs = read('8sIIII12xI', opt + 240 + 40 * i)
        assert rva == (end + section_align - 1) // section_align * section_align
        assert not pos % file_align and not length % file_align and pos + length <= len(raw)
        assert attrs & 0xA0000000 != 0xA0000000
        image[rva : rva + length] = raw[pos : pos + length]
        name = name.rstrip(b'\0')
        sections[name] = range(rva, rva + size)
        flags[name] = attrs
        end = rva + size
    assert image_size == (end + section_align - 1) // section_align * section_align

    def directory(index):
        return read('II', opt + 112 + index * 8)

    def pointer(rva):
        return struct.unpack_from('<Q', image, rva)[0]

    gp, reserved = directory(8)
    assert gp in sections[b'.sdata'] and reserved == 0
    assert flags[b'.sdata'] == 0xC0000040
    start, size = directory(3)
    assert size >= 12 and size % 12 == 0
    code = [sections[name] for name in flags if flags[name] & 0x20]
    starts = set()
    handlers = set()
    last = 0
    for begin, end, info in struct.iter_unpack('<III', image[start : start + size]):
        assert begin >= last and end > begin
        assert any(begin in span and end - 1 in span for span in code)
        starts.add(begin)
        assert info in sections[b'.xdata'] and pointer(info) >> 48 == 1
        words, attributes, _ = struct.unpack_from('<IHH', image, info)
        if attributes:
            handler = pointer(info + 8 + 8 * words)
            assert handler in sections[b'.text']
            handlers.add(handler)
        last = end

    pos, size = directory(5)
    limit = pos + size
    relocated = set()
    delta = 0x120000000 - base
    while pos < limit:
        page, block = struct.unpack_from('<II', image, pos)
        assert block >= 8 and not block % 4 and not page % 4096
        for (item,) in struct.iter_unpack('<H', image[pos + 8 : pos + block]):
            if not item:
                continue
            assert item >> 12 == 10
            rva = page + (item & 4095)
            assert rva not in relocated
            relocated.add(rva)
            struct.pack_into('<Q', image, rva, pointer(rva) + delta)
        pos += block
    assert pos == limit
    if entry:
        assert entry in relocated and entry + 8 in relocated
        assert any(pointer(entry) - base - delta in span for span in code)
        assert pointer(entry + 8) == base + delta + gp
    else:
        assert dll and (kernel or subsystem == 3 or exports is not None)

    if kernel or (dll and (subsystem == 3 or exports is not None)):
        export, size = directory(0)
        assert size and export
        first, count, named, table, names, ordinals = struct.unpack_from('<6I', image, export + 16)
        symbols = {}
        for i in range(named):
            (name,) = struct.unpack_from('<I', image, names + 4 * i)
            (index,) = struct.unpack_from('<H', image, ordinals + 2 * i)
            assert index < count
            (address,) = struct.unpack_from('<I', image, table + 4 * index)
            assert address and address < image_size
            symbols[image[name : image.index(0, name)].decode('ascii')] = address
        assert len(symbols) == named and list(symbols) == sorted(symbols)
        if not kernel and path.name == 'ntdll.dll':
            assert not entry and directory(1) == (0, 0)
            return symbols
        if path.name in ('ntemudll.dll', 'lxabi.dll'):
            name = 'NtEmulatorEntry' if path.name == 'ntemudll.dll' else 'LxInitialize'
            assert not entry and name in symbols
            descriptor = symbols[name]
            assert descriptor in relocated and descriptor + 8 in relocated
            assert pointer(descriptor) - base - delta in sections[b'.text']
            assert pointer(descriptor + 8) == base + delta + gp

    if dll and subsystem == 3:
        assert not entry
        assert flags[b'INIT'] == 0x62000020 and flags[b'INITDATA'] == 0xC2000040
        assert flags[b'PAGE'] == 0x60000020
        assert (first, count, named) == (2, 9, 5)
        assert struct.unpack_from('<5H', image, ordinals) == (6, 8, 2, 0, 7)
        init, gap, data, _, _, page, alias = struct.unpack_from('<7I', image, table)
        for offset, target in enumerate((b'sample.Sum', b'sample.#2'), 7):
            (address,) = struct.unpack_from('<I', image, table + 4 * offset)
            assert export <= address < export + size
            assert image[address : image.index(0, address)] == target
        assert init == alias and not gap
        # Keyboard layout consumers retain only the .data section.
        name = image.index("Layout key".encode("utf-16le"))
        assert name in sections[b".data"]
        assert any(pointer(rva) == base + delta + name for rva in relocated if rva in sections[b".data"])
        tls, length = directory(9)
        assert length == 40 and all(tls + i in relocated for i in range(0, 32, 8))
        start, end, index, callbacks = (pointer(tls + i) - base - delta for i in range(0, 32, 8))
        assert end - start == 4 and struct.unpack_from('<I', image, start) == (42,)
        assert index in sections[b'.sdata'] or index in sections[b'.bss']
        assert pointer(callbacks) == init + base + delta and pointer(callbacks + 8) == 0
        address = pointer(init) - base - delta
        assert address in sections[b'INIT'] and address in starts
        assert pointer(page) - base - delta in sections[b'PAGE']
        assert data in sections[b'INITDATA'] and data in relocated
        assert struct.unpack_from('<I', image, pointer(data) - base - delta) == (42,)
        return

    if kernel or exports is not None:
        imports, size = directory(1)
        iat, length = directory(12)
        assert size >= 40 and length and length % 8 == 0
        modules = {}
        slot = iat
        limit = imports + size
        while any(image[imports : imports + 20]):
            assert imports + 40 <= limit
            lookup, module, first = struct.unpack_from('<I8xII', image, imports)
            dll_name = image[module : image.index(0, module)].decode('ascii')
            assert first == slot and dll_name not in modules
            names = set()
            while pointer(slot):
                assert slot + 8 < iat + length
                start = pointer(slot) + 2
                name = image[start : image.index(0, start)].decode('ascii')
                assert name not in names
                names.add(name)
                slot += 8
            slot += 8
            assert image[lookup : lookup + slot - first] == image[first:slot]
            modules[dll_name] = names
            imports += 20
        assert slot == iat + length
        if kernel:
            return symbols, modules
        if path.stem == 'ntimageexec_win32':
            assert {'CreateProcessW', 'GetLastError'} <= modules.pop('kernel32.dll')
        assert modules.keys() == {'ntdll.dll'}
        names = modules['ntdll.dll']
        assert names <= exports.keys(), names - exports.keys()
        assert 'NtTerminateProcess' in names
        if path.stem == 'ntclone_test':
            tls, length = directory(9)
            assert length == 40 and tls in sections[b'.rdata']
            assert all(tls + i in relocated for i in (0, 8, 16))
            start, end, index = (pointer(tls + i) - base - delta for i in (0, 8, 16))
            assert end - start == 4 and struct.unpack_from('<I', image, start) == (0x12345678,)
            assert index in sections[b'.sdata'] or index in sections[b'.bss']
            assert not pointer(tls + 24)
        if path.stem == 'smss':
            assert handlers and 'RtlUnwindEx' in names
        if path.stem in ('ntinit', 'smss'):
            root, size = directory(2)
            assert root in sections[b'.rsrc'] and size
            node = root
            for expected in (16, 1, None):  # RT_VERSION, ID, language
                key, offset = struct.unpack_from('<II', image, node + 16)
                assert expected is None or key == expected
                node = root + (offset & 0x7FFFFFFF)
            data, length = struct.unpack_from('<II', image, node)
            assert data in sections[b'.rsrc']
            assert path.name.encode('utf-16le') in image[data : data + length]
        print(f'{path.name}: IA-64 subsystem {subsystem}, {len(names)} imports from ntdll.dll')
        return

    assert len(relocated) >= 6 and len(sections[b'.bss']) >= 32768
    assert any(pointer(p) - base - delta in sections[b'.bss'] for p in relocated)
    if dll:
        assert flags[b'PAGECONS'] == 0x40000040 and flags[b'PAGEDATA'] == 0xC0000040
        current = sections[b'PAGEDATA'].start
        events = sections[b'PAGECONS'].start
        assert current in relocated and pointer(current) == base + delta + events
        for slot, value in ((events, 0xACA73F8E), (events + 8, 0xCB3A4006)):
            assert slot in relocated
            guid = pointer(slot) - base - delta
            assert guid in sections[b'.rdata']
            assert struct.unpack_from('<I', image, guid) == (value,)
        export, size = directory(0)
        assert size and export
        count, named, table, names, ordinals = struct.unpack_from('<5I', image, export + 20)
        assert count == named == 2
        assert struct.unpack_from('<HH', image, ordinals) == (0, 1)
        function, variable = struct.unpack_from('<II', image, names)
        assert image[function : function + 4] == b'Sum\0'
        assert image[variable : variable + 6] == b'Value\0'
        descriptor, value = struct.unpack_from('<II', image, table)
        assert descriptor in relocated and pointer(descriptor + 8) == base + delta + gp
        assert value in sections[b'.sdata'] or value in sections[b'.bss']
    if subsystem == 10:
        delay, size = directory(13)
        assert size == 64 and not any(image[delay + 32 : delay + 64])
        attrs, name, handle, iat, lookup, bound, unload, timestamp = struct.unpack_from('<8I', image, delay)
        assert attrs == 1 and not (bound or unload or timestamp)
        assert image[name : image.index(0, name)] == b'delayed.dll'
        assert handle in sections[b'.sdata'] and not pointer(handle)
        symbol = pointer(lookup) + 2
        assert image[symbol : image.index(0, symbol)] == b'Evaluate'
        assert pointer(lookup + 8) == (1 << 63) | 121
        assert pointer(lookup + 16) == pointer(iat + 16) == 0
        for slot in (iat, iat + 8):
            descriptor = pointer(slot) - base - delta
            assert slot in relocated and descriptor in relocated
            assert pointer(descriptor) - base - delta in sections[b'.text']
            assert pointer(descriptor + 8) == base + delta + gp
    if subsystem == 1 and not dll:
        imports, size = directory(1)
        iat, length = directory(12)
        assert size >= 40 and length == 24
        lookup, module, first = struct.unpack_from('<I8xII', image, imports)
        assert first == iat and image[module : module + 11] == b'sample.dll\0'
        assert image[lookup : lookup + length] == image[iat : iat + length]
        assert image[pointer(iat) + 2 : pointer(iat) + 6] == b'Sum\0'
        assert image[pointer(iat + 8) + 2 : pointer(iat + 8) + 8] == b'Value\0'
        assert pointer(iat + 16) == 0


if sys.argv[1] == '--sections':
    verify(sys.argv[2], 3, True)
elif sys.argv[1] == '--kernel':
    images = {}
    for path in map(Path, sys.argv[2:]):
        name = 'bootvid.dll' if path.name == 'lfbbvid.dll' else path.name
        images[name] = verify(path, 1, path.suffix == '.dll', kernel=True)
    for name, (symbols, modules) in images.items():
        for module, imports in modules.items():
            exports = images[module][0].keys()
            assert imports <= exports, (name, module, imports - exports)
        print(f'{name}: {len(symbols)} exports, imports from {", ".join(modules)}')
elif sys.argv[1] == '--native':
    exports = verify(sys.argv[2], 3, True)
    for path in map(Path, sys.argv[3:]):
        subsystem = {'psxtest': 7, 'psxcat': 7, 'ntimageexec_win32': 3}.get(path.stem, 1)
        verify(path, subsystem, path.suffix == '.dll', exports)
else:
    verify(sys.argv[1], 10, False)
    verify(sys.argv[2], 1, True)
    verify(sys.argv[3], 1, False)
