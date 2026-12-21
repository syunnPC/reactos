#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

"""Link freestanding IA-64 objects with GNU ld and emit a PE32+ image."""

import argparse
import os
import re
import struct
import subprocess
import tempfile
from dataclasses import dataclass
from itertools import groupby
from pathlib import Path

PAGE = 8192
FILE_ALIGN = 512
CODE = 0x60000020
READ = 0x40000040
WRITE = 0xC0000040
BSS = 0xC0000080
DISCARD = 0x02000000
SUBSYSTEMS = {'native': 1, 'windows': 2, 'console': 3, 'posix': 7, 'efi-app': 10, 'efi-boot': 11, 'efi-runtime': 12}
SECTIONS = {
    '.text': ('.text', CODE),
    '.rdata': ('.rdata', READ),
    '.IA_64.unwind_info': ('.xdata', READ),
    '.IA_64.unwind': ('.pdata', READ),
    '.sdata': ('.sdata', WRITE),
    '.data': ('.data', WRITE),
    '.bss': ('.bss', BSS),
    'PAGE': ('PAGE', CODE),
    'PAGECONS': ('PAGECONS', READ),
    'PAGEDATA': ('PAGEDATA', WRITE),
    'INIT': ('INIT', CODE | DISCARD),
    'INITDATA': ('INITDATA', WRITE | DISCARD),
}
R_IA64_REL64LSB = 0x6F
R_IA64_IPLTLSB = 0x81
R_IA64_GPREL22 = 0x2A
R_IA64_LTOFF22 = 0x32
R_IA64_LTOFF22X = 0x86
R_IA64_LDXMOV = 0x87


def align(n, unit):
    return (n + unit - 1) & -unit


@dataclass
class Section:
    rva: int
    size: int
    data: bytearray
    flags: int

    def contains(self, rva, size=1):
        return self.rva <= rva and rva + size <= self.rva + self.size


def in_code(sections, rva, size=1):
    return any(s.flags & 0x20 and s.contains(rva, size) for s in sections.values())


def elf_headers(raw, expected):
    ident, kind, machine, _, entry, _, offset = struct.unpack_from('<16sHHIQQQ', raw)
    if ident[:6] != b'\x7fELF\x02\x01' or (kind, machine) != (expected, 50):
        raise ValueError('expected a little-endian IA-64 ELF file')
    stride, count, names = struct.unpack_from('<HHH', raw, 58)
    headers = [struct.unpack_from('<IIQQQQIIQQ', raw, offset + i * stride) for i in range(count)]
    return headers, entry, names


def read_elf(path):
    raw = path.read_bytes()
    headers, entry, names = elf_headers(raw, 3)
    strings = headers[names][4]
    sections = {}
    relocs = []
    tls = 0
    for index, kind, flags, rva, pos, size, link, _, _, stride in headers:
        if kind == 2:  # SHT_SYMTAB
            names = headers[link][4]
            for off in range(pos, pos + size, stride):
                symbol, _, _, section, value = struct.unpack_from('<IBBHQ', raw, off)
                if section and raw.startswith(b'_tls_used\0', names + symbol):
                    tls = value
                    break
        if not flags & 2 or not size:
            continue
        name = raw[strings + index : raw.index(0, strings + index)].decode()
        if name in ('.dynamic', '.dynsym', '.dynstr', '.hash', '.gnu.hash'):
            continue
        data = bytearray() if kind == 8 else bytearray(raw[pos : pos + size])
        if name == '.rela.dyn':
            relocs.extend(struct.iter_unpack('<QQq', data))
        elif name in SECTIONS:
            pe_name, attrs = SECTIONS[name]
            sections[pe_name] = Section(rva, size, data, attrs)
        else:
            raise ValueError(f'unhandled allocated ELF section {name}')
    if entry and (not in_code(sections, entry) or entry % 16):
        raise ValueError('invalid IA-64 entry bundle')
    return sections, relocs, entry, tls


def unwind(sections, base, gp, descriptors):
    table = sections['.pdata']
    info = sections['.xdata']
    data = sections['.sdata']
    converted = set()
    result = bytearray()
    last = 0
    for start, end, address in sorted(struct.iter_unpack('<QQQ', table.data)):
        if start < last or end <= start or not in_code(sections, start, end - start):
            raise ValueError('invalid IA-64 unwind range')
        if not info.contains(address, 8) or address % 8:
            raise ValueError('invalid IA-64 unwind info pointer')
        words, flags, version = struct.unpack_from('<IHH', info.data, address - info.rva)
        length = 8 + words * 8
        if version != 1 or flags & ~3 or not info.contains(address, length + (8 if flags else 0)):
            raise ValueError('invalid IA-64 unwind header')
        if flags and address not in converted:
            # ELF names a GOT slot relative to gp. NT stores the handler's code RVA.
            pos = address - info.rva + length
            (offset,) = struct.unpack_from('<q', info.data, pos)
            if offset % 8 or not data.contains(gp + offset, 8):
                raise ValueError('invalid IA-64 personality offset')
            (pointer,) = struct.unpack_from('<Q', data.data, gp + offset - data.rva)
            if pointer - base not in descriptors:
                raise ValueError('invalid IA-64 personality descriptor')
            struct.pack_into('<Q', info.data, pos, descriptors[pointer - base])
            converted.add(address)
        result += struct.pack('<III', start, end, address)
        last = end
    # Keep ld's virtual extent when compaction would move the next section.
    if align(len(result), PAGE) == align(table.size, PAGE):
        table.size = len(result)
    table.data = result


def relocate(sections, relocs, base, gp):
    fixups = []
    descriptors = {}
    for rva, kind, addend in relocs:
        # GNU ld has resolved all symbol references. IPLT covers both plabel words.
        if kind == R_IA64_REL64LSB:
            values = [addend]
        elif kind == R_IA64_IPLTLSB:
            if addend % 16 or not in_code(sections, addend):
                raise ValueError('invalid procedure descriptor')
            descriptors[rva] = addend
            values = [addend, gp]
        else:
            raise ValueError(f'unsupported dynamic relocation {kind:#x} at {rva:#x}')
        for name, section in sections.items():
            if name in ('.sdata', '.data', '.rdata', 'INITDATA', 'PAGECONS', 'PAGEDATA') and section.contains(
                rva, len(values) * 8
            ):
                break
        else:
            raise ValueError(f'invalid relocation destination {rva:#x}')
        for value in values:
            struct.pack_into('<Q', section.data, rva - section.rva, base + value)
            fixups.append(rva)
            rva += 8

    blocks = bytearray()
    # PE base relocation blocks always describe 4 KiB, even on Itanium.
    for page, group in groupby(sorted(fixups), lambda x: x & ~4095):
        offsets = [0xA000 | (rva - page) for rva in group]
        if len(offsets) % 2:
            offsets.append(0)
        blocks += struct.pack('<II', page, 8 + 2 * len(offsets))
        blocks += struct.pack(f'<{len(offsets)}H', *offsets)
    return blocks, descriptors


@dataclass
class Export:
    name: str
    symbol: str
    ordinal: int = 0
    data: bool = False
    noname: bool = False
    forwarder: bool = False


def read_exports(args):
    records = [
        Export(name, name, data=name in args.export_data) for name in sorted(set(args.export + args.export_data))
    ]
    if args.definition:
        for line in args.definition.read_text().splitlines():
            fields = line.partition(';')[0].split()
            if not fields or fields[0] in ('NAME', 'LIBRARY', 'EXPORTS'):
                continue
            name, _, alias = fields[0].partition('=')
            ordinal = next((int(f[1:]) for f in fields[1:] if f.startswith('@')), 0)
            records.append(Export(name, alias or name, ordinal, 'DATA' in fields, 'NONAME' in fields, '.' in alias))

    used = set()
    for record in records:
        if record.ordinal:
            if record.ordinal in used or not 0 < record.ordinal <= 0xFFFF:
                raise ValueError(f'invalid or duplicate export ordinal {record.ordinal}')
            used.add(record.ordinal)
    free = 1
    for record in records:
        if not record.ordinal:
            while free in used:
                free += 1
            if free > 0xFFFF:
                raise ValueError('no free export ordinal')
            record.ordinal = free
            free += 1
    return records


def exports(rva, module, records, values):
    base = min(record.ordinal for record in records)
    count = max(record.ordinal for record in records) - base + 1
    named = sorted((e for e in records if not e.noname), key=lambda e: e.name)
    addresses = rva + 40
    names = addresses + 4 * count
    ordinals = names + 4 * len(named)
    strings = ordinals + 2 * len(named)
    table = bytearray(strings - rva)
    struct.pack_into('<12x7I', table, 0, strings, base, count, len(named), addresses, names, ordinals)
    table += module.encode('ascii') + b'\0'
    local = iter(values)
    for record in records:
        if record.forwarder:
            # A forwarder is an ASCII string inside the export directory.
            value = rva + len(table)
            table += record.symbol.encode('ascii') + b'\0'
        else:
            value = next(local)
        struct.pack_into('<I', table, addresses - rva + 4 * (record.ordinal - base), value)
    for i, record in enumerate(named):
        struct.pack_into('<I', table, names - rva + 4 * i, rva + len(table))
        struct.pack_into('<H', table, ordinals - rva + 2 * i, record.ordinal - base)
        table += record.name.encode('ascii') + b'\0'
    return table


def imports(rva, modules, delayed, data, offset, directories):
    table = bytearray(20 * (len(modules) + 1) if modules else 0)

    def lookup_table(module, names):
        dll = rva + len(table)
        table.extend(module.encode('ascii') + b'\0')
        table.extend(bytes(-len(table) % 8))
        lookup = len(table)
        table.extend(bytes(8 * (len(names) + 1)))
        for i, (name, ordinal) in enumerate(names.items()):
            if ordinal:
                struct.pack_into('<Q', table, lookup + 8 * i, (1 << 63) | ordinal)
                continue
            table.extend(bytes(len(table) % 2))
            struct.pack_into('<Q', table, lookup + 8 * i, rva + len(table))
            table.extend(b'\0\0' + name.encode('ascii') + b'\0')
        return dll, lookup

    start = offset
    for i, (module, names) in enumerate(modules.items()):
        dll, lookup = lookup_table(module, names)
        struct.pack_into('<I8xII', table, i * 20, rva + lookup, dll, data.rva + offset)
        length = 8 * (len(names) + 1)
        data.data[offset : offset + length] = table[lookup : lookup + length]
        offset += length
    if modules:
        directories[1] = (rva, len(table))
        directories[12] = (data.rva + start, offset - start)

    # The delay IAT already contains relocated lazy procedure descriptors.
    if delayed:
        descriptors = offset
        size = 32 * (len(delayed) + 1)
        directories[13] = (data.rva + descriptors, size)
        offset += size
        for i, (module, names) in enumerate(delayed.items()):
            dll, lookup = lookup_table(module, names)
            handle = data.rva + offset
            struct.pack_into('<5I', data.data, descriptors + 32 * i, 1, dll, handle, handle + 8, rva + lookup)
            offset += 8 * (len(names) + 2)
    return table


def resources(rva, paths):
    """Merge Win32 .res records by type, name and language."""
    root = {}

    def identifier(pos):
        if raw[pos : pos + 2] == b'\xff\xff':
            return struct.unpack_from('<H', raw, pos + 2)[0], pos + 4
        start = pos
        while struct.unpack_from('<H', raw, pos)[0]:
            pos += 2
        return raw[start:pos].decode('utf-16le'), pos + 2

    for path in paths:
        raw = Path(path).read_bytes()
        pos = 0
        while pos < len(raw):
            size, header = struct.unpack_from('<II', raw, pos)
            data = pos + header
            kind, cursor = identifier(pos + 8)
            name, cursor = identifier(cursor)
            cursor = align(cursor, 4)
            if cursor + 16 > data or data + size > len(raw):
                raise ValueError(f'invalid resource record in {path}')
            (language,) = struct.unpack_from('<H', raw, cursor + 6)
            pos = align(data + size, 4)
            if not kind and not name and not size:
                continue
            languages = root.setdefault(kind, {}).setdefault(name, {})
            if language in languages:
                raise ValueError(f'duplicate resource {kind}/{name}/{language}')
            languages[language] = raw[data : data + size]

    table = bytearray()

    def directory(entries):
        names = sorted((k for k in entries if isinstance(k, str)), key=str.upper)
        ids = sorted(k for k in entries if isinstance(k, int))
        table.extend(struct.pack('<12xHH', len(names), len(ids)))
        slot = len(table)
        table.extend(bytes(8 * len(entries)))
        for key in names + ids:
            value = entries[key]
            if isinstance(key, str):
                text = key.encode('utf-16le')
                key = len(table) | 0x80000000
                table.extend(struct.pack('<H', len(text) // 2) + text)
                table.extend(bytes(-len(table) % 4))
            if isinstance(value, dict):
                struct.pack_into('<II', table, slot, key, len(table) | 0x80000000)
                directory(value)
            else:
                struct.pack_into('<II', table, slot, key, len(table))
                table.extend(struct.pack('<II8x', rva + len(table) + 16, len(value)))
                table.extend(value)
                table.extend(bytes(-len(table) % 4))
            slot += 8

    directory(root)
    return table


def emit(args, sections, directories, entry):
    pe = 128
    opt = pe + 24
    headers = align(opt + 240 + 40 * len(sections), FILE_ALIGN)
    image = bytearray(headers)
    image[:2] = b'MZ'
    struct.pack_into('<I', image, 60, pe)
    # Executable, large-address aware, without COFF symbols, line numbers or debug data.
    flags = 0x22E | (0x2000 if args.dll else 0)
    struct.pack_into('<4sHH12xHH', image, pe, b'PE\0\0', 0x200, len(sections), 240, flags)
    sizes = {CODE: 0, READ: 0, BSS: 0}
    code_base = 0
    end = align(headers, PAGE)
    for index, (name, section) in enumerate(sections.items()):
        if section.rva != end:
            raise ValueError(f'invalid placement of {name} at {section.rva:#x}, expected {end:#x}')
        end = align(section.rva + section.size, PAGE)
        length = align(len(section.data), FILE_ALIGN)
        pos = len(image) if length else 0
        struct.pack_into(
            '<8sIIII12xI',
            image,
            opt + 240 + index * 40,
            name.encode(),
            section.size,
            section.rva,
            length,
            pos,
            section.flags,
        )
        image += section.data
        image += bytes(length - len(section.data))
        if section.flags == BSS:
            sizes[BSS] += section.size
        elif section.flags & 0x20:
            code_base = code_base or section.rva
            sizes[CODE] += length
        else:
            sizes[READ] += length

    struct.pack_into(
        '<HBBIIIIIQII',
        image,
        opt,
        0x20B,
        1,
        0,
        sizes[CODE],
        sizes[READ],
        sizes[BSS],
        entry,
        code_base,
        args.image_base,
        PAGE,
        FILE_ALIGN,
    )
    struct.pack_into('<HH4xHH4xII', image, opt + 40, 5, 2, 5, 2, end, headers)
    struct.pack_into(
        '<HHQQQQII',
        image,
        opt + 68,
        SUBSYSTEMS[args.subsystem],
        0x140 if not args.subsystem.startswith('efi-') else 0,
        0x100000,
        PAGE,
        0x100000,
        PAGE,
        0,
        16,
    )
    for index, (address, size) in directories.items():
        struct.pack_into('<II', image, opt + 112 + index * 8, address, size)
    checksum = sum(x[0] for x in struct.iter_unpack('<H', image))
    while checksum > 0xFFFF:
        checksum = (checksum >> 16) + (checksum & 0xFFFF)
    struct.pack_into('<I', image, opt + 64, checksum + len(image))
    args.output.write_bytes(image)


def convert(args, path, modules, delayed):
    sections, relocs, code, tls = read_elf(path)
    data = sections['.sdata']
    (entry,) = struct.unpack_from('<Q', data.data)
    if args.entry == '0':
        # The first PE reference holds the linker-defined gp for entryless DLLs.
        gp, entry = entry, 0
    else:
        ro = sections['.rdata']
        if not ro.contains(entry, 16):
            raise ValueError('entry descriptor is missing')
        ip, gp = struct.unpack_from('<QQ', ro.data, entry - ro.rva)
        if ip != code:
            raise ValueError('invalid procedure entry')
    if not data.contains(gp):
        raise ValueError('invalid global pointer')
    blocks, descriptors = relocate(sections, relocs, args.image_base, gp)

    def reference(index):
        return struct.unpack_from('<Q', data.data, 8 * index)[0] - args.image_base

    if args.entry != '0' and (entry not in descriptors or entry != reference(0)):
        raise ValueError('entry does not resolve to a procedure descriptor')
    directories = {8: (gp, 0)}
    if tls:
        if not any(section.contains(tls, 40) for section in sections.values()):
            raise ValueError('invalid TLS directory')
        directories[9] = (tls, 40)
    if '.pdata' in sections:
        unwind(sections, args.image_base, gp, descriptors)
        table = sections['.pdata']
        directories[3] = (table.rva, len(table.data))

    end = max(align(s.rva + s.size, PAGE) for s in sections.values())

    def append(name, index, content, flags=READ):
        nonlocal end
        sections[name] = Section(end, len(content), content, flags)
        if index is not None:
            directories[index] = (end, len(content))
        end += align(len(content), PAGE)

    if args.export:
        values = [reference(i) for i in range(1, len(args.local_exports) + 1)]
        for record, value in zip(args.local_exports, values):
            if not record.data and value not in descriptors:
                raise ValueError(f'{record.name} is not a procedure descriptor')
        append('.edata', 0, exports(end, args.output.name, args.export, values))
    if modules or delayed:
        offset = 8 * (1 + len(args.local_exports))
        append('.idata', None, imports(end, modules, delayed, data, offset, directories))
    if args.resources:
        append('.rsrc', 2, resources(end, args.resources))
    append('.reloc', 5, blocks, READ | DISCARD)
    emit(args, sections, directories, entry)


def assembly(args, modules, delayed):
    # Let ld allocate canonical function descriptors, including those for exports.
    yield '.section .peptr,"aw","progbits"'
    yield '.align 8'
    yield 'data8 __gp#' if args.entry == '0' else f'data8 @fptr({args.entry}#)'
    for record in args.local_exports:
        yield f'data8 {record.symbol}#' if record.data else f'data8 @fptr({record.symbol}#)'
    for names in modules.values():
        yield from import_assembly(names, args.data_names)
    if delayed:
        yield Path(__file__).with_name('delayload.S').read_text()
        yield '.section .iat,"aw","progbits"'
        for i in range(len(delayed)):
            yield f'.Ldelay{i}: .skip 32'
        yield '.skip 32'
        for i, names in enumerate(delayed.values()):
            yield from import_assembly(names, args.data_names, i)
    for alias, name in args.aliases.items():
        yield f'.global __imp_{alias}'
        yield f'.set __imp_{alias}, __imp_{name}'
        if name not in args.data_names:
            yield f'.global {alias}'
            yield f'.set {alias}, {name}'


def import_assembly(names, data_names, index=None):
    yield '.section .iat,"aw","progbits"'
    if index is not None:
        yield 'data8 0'  # Module handle
    for name in names:
        yield f'.global __imp_{name}'
        value = f'@fptr(.Lload_{name}#)' if index is not None else '0'
        yield f'__imp_{name}: data8 {value}'
    yield 'data8 0'
    # Tail-call through the imported plabel. The caller restores gp.
    yield '.text'
    for name in names:
        if name in data_names:
            continue
        if index is not None:
            yield f"""
.align 16
.proc .Lload_{name}
.Lload_{name}:
    addl r14 = @gprel(.Ldelay{index}#), gp
    addl r15 = @gprel(__imp_{name}#), gp
    br.sptk.many .Lresolve
.endp .Lload_{name}
"""
        yield f"""
.align 16
.global {name}
.proc {name}
{name}:
    addl r14 = @gprel(__imp_{name}#), gp
    ld8 r14 = [r14]
    ld8 r15 = [r14], 8
    mov b6 = r15
    ld8 gp = [r14]
    br.sptk.many b6
.endp {name}
"""


def bind_data(path, symbols):
    # A PIC data reference loads the object's address from the GOT. Use the
    # corresponding IAT slot instead and preserve the load during relaxation.
    raw = bytearray(path.read_bytes())
    headers, _, _ = elf_headers(raw, 1)
    for _, kind, _, _, offset, size, link, target, _, stride in headers:
        if kind != 4 or not headers[target][2] & 2:  # SHT_RELA for SHF_ALLOC
            continue
        symtab = headers[link]
        strings = headers[symtab[6]][4]
        for pos in range(offset, offset + size, stride):
            _, reloc, index, addend = struct.unpack_from('<QIIq', raw, pos)
            name, _, _, section = struct.unpack_from('<IBBH', raw, symtab[4] + index * symtab[9])
            if section or not name:
                continue
            start = strings + name
            symbol = raw[start : raw.index(0, start)].decode()
            if symbol not in symbols:
                continue
            if reloc == R_IA64_LDXMOV:
                struct.pack_into('<Q', raw, pos + 8, 0)  # R_IA64_NONE
            elif reloc in (R_IA64_LTOFF22, R_IA64_LTOFF22X) and not addend:
                struct.pack_into('<I', raw, pos + 8, R_IA64_GPREL22)
            else:
                raise ValueError(f'unsupported reference to imported data {symbol} ({reloc:#x})')
    path.write_bytes(raw)


def classify_exports(partial, records):
    # A .def can use DATA to request only an IAT symbol in the import
    # library (e.g. msvcrt!_onexit). The actual export still needs a
    # function descriptor whenever its definition is an ELF function.
    raw = partial.read_bytes()
    headers, _, _ = elf_headers(raw, 1)
    functions = set()
    for _, kind, _, _, offset, size, link, _, _, stride in headers:
        if kind != 2:  # SHT_SYMTAB
            continue
        strings = headers[link][4]
        for pos in range(offset, offset + size, stride):
            name, info, _, section = struct.unpack_from('<IBBH', raw, pos)
            if section and info >> 4 and info & 15 == 2:  # non-local STT_FUNC
                start = strings + name
                functions.add(raw[start : raw.index(0, start)])
    for record in records:
        if record.data and record.symbol.encode() in functions:
            record.data = False


def resolve_imports(args, inputs, directory):
    # Let ld extract archive members before selecting imports, including when
    # the startup routine itself lives in a static library.
    partial = Path(directory) / 'partial.o'
    roots = [f'--undefined={name}' for name in args.roots]
    options = []
    if args.merge_rdata:
        # Merge input constants before laying out the image. Keep function
        # descriptors, unwind tables and the global offset table separate.
        script = Path(directory) / 'merge.lds'
        script.write_text('SECTIONS { .data : { *(.data .data.* .rodata .rodata.* .gnu.linkonce.r.*) } }')
        options = ['-T', script]
    subprocess.run([args.cross + 'ld', '-r', '-o', partial, *options, *roots, *inputs], check=True)
    if args.merge_rdata:
        inputs[:] = [partial]
    if any(record.data for record in args.local_exports):
        classify_exports(partial, args.local_exports)
    if not args.implib:
        return {}
    symbols = subprocess.check_output([args.cross + 'nm', '-u', '-P', partial], text=True)
    needed = {line.split()[0] for line in symbols.splitlines() if line.split()[1] == 'U'}
    definitions = {}
    for path in args.implib:
        module = None
        for line in path.read_text().splitlines():
            fields = line.partition(';')[0].split()
            if not fields:
                continue
            if fields[0] in ('NAME', 'LIBRARY'):
                module = fields[1]
                continue
            if not module or 'PRIVATE' in fields:
                continue
            public, _, target = fields[0].partition('==')
            name = public.partition('=')[0]
            definitions.setdefault((module, name), (target, fields[1:]))

    direct = {}
    for (module, name), (target, flags) in definitions.items():
        indirect = '__imp_' + name
        if indirect not in needed and name not in needed:
            continue
        # An import alias uses the canonical symbol's kind and ordinal.
        if target:
            args.aliases[name] = target
            if (module, target) in definitions:
                flags = definitions[module, target][1]
        symbol = target or name
        if 'NONAME' in flags:
            ordinal = next((int(f[1:]) for f in flags if f.startswith('@')), 0)
            if not 0 < ordinal <= 0xFFFF:
                raise ValueError(f'invalid import ordinal for {module}!{symbol}')
            args.ordinals[module, symbol] = ordinal
        if 'DATA' in flags and name in needed:
            direct[name] = symbol
        imports = args.import_data if 'DATA' in flags else args.imports
        imports.append(f'{module}!{symbol}')
        needed.discard(name)
        needed.discard(indirect)
    if direct:
        bind_data(partial, direct)
        inputs[:] = [partial]
    return direct


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-o', '--output', required=True, type=Path)
    parser.add_argument('-e', '--entry', required=True)
    parser.add_argument('--image-base', type=lambda v: int(v, 0), default=0x140000000)
    parser.add_argument('--subsystem', choices=SUBSYSTEMS, default='native')
    parser.add_argument('--def', dest='definition', type=Path)
    parser.add_argument('--dll', action='store_true')
    parser.add_argument('--merge-rdata', action='store_true')
    parser.add_argument('--delayload', action='append', default=[], type=str.lower)
    parser.add_argument('--implib', type=Path, action='append', default=[])
    parser.add_argument('--import', dest='imports', metavar='DLL!NAME', action='append', default=[])
    parser.add_argument('--import-data', metavar='DLL!NAME', action='append', default=[])
    parser.add_argument('--export', metavar='NAME', action='append', default=[])
    parser.add_argument('--export-data', metavar='NAME', action='append', default=[])
    parser.add_argument('-L', dest='paths', action='append', default=[])
    parser.add_argument('-l', dest='libraries', action='append', default=[])
    parser.add_argument('--cross', default=os.environ.get('CROSS_COMPILE', 'ia64-linux-gnu-'))
    parser.add_argument('objects', nargs='+')
    args = parser.parse_args()
    if not 0 <= args.image_base < (1 << 64) or args.image_base % 65536:
        parser.error('image base must be a nonnegative multiple of 64 KiB')
    if set(args.export_data).intersection([args.entry] + args.export):
        parser.error('cannot export the same symbol as a function and as data')
    try:
        args.export = read_exports(args)
    except ValueError as error:
        parser.error(str(error))
    args.local_exports = [e for e in args.export if not e.forwarder]
    args.roots = [e.symbol for e in args.local_exports]
    if args.entry != '0':
        args.roots.append(args.entry)
    args.resources = [obj for obj in args.objects if obj.endswith('.res')]
    inputs = ['-L' + path for path in args.paths] + ['--start-group']
    inputs.extend(obj for obj in args.objects if obj not in args.resources)
    inputs.extend('-l' + lib for lib in args.libraries)
    inputs.append('--end-group')
    args.aliases = {}
    args.ordinals = {}
    with tempfile.TemporaryDirectory() as directory:
        try:
            link(args, inputs, directory)
        except (ValueError, struct.error) as error:
            parser.error(str(error))


def link(args, inputs, directory):
    if args.delayload:
        args.roots.append('__delayLoadHelper2')
    direct = {}
    if args.implib or args.merge_rdata or any(record.data for record in args.local_exports):
        direct = resolve_imports(args, inputs, directory)
    args.data_names = set()
    modules = {}
    delayed = {}
    for item in dict.fromkeys(args.imports + args.import_data):
        module, _, name = item.partition('!')
        if not module or not name:
            raise ValueError('expected DLL!NAME')
        target = delayed if module.lower() in args.delayload else modules
        target.setdefault(module, {})[name] = args.ordinals.get((module, name))
        if item in args.import_data:
            if target is delayed:
                raise ValueError(f'cannot delay-load data {item}')
            args.data_names.add(name)
    symbols = set(args.roots).union(args.aliases, *modules.values(), *delayed.values())
    for name in symbols:
        if not re.fullmatch(r'[a-zA-Z_.$][a-zA-Z_0-9.$]*', name):
            raise ValueError(f'invalid assembly symbol {name!r}')

    refs = Path(directory) / 'refs.o'
    elf = Path(directory) / 'image.elf'
    script = Path(__file__).with_name('image.lds')
    bindings = [f'--defsym={name}=__imp_{target}' for name, target in direct.items()]
    subprocess.run(
        [args.cross + 'as', '-o', refs], check=True, text=True, input='\n'.join(assembly(args, modules, delayed)) + '\n'
    )
    subprocess.run(
        [
            args.cross + 'ld',
            '-pie',
            '-Bsymbolic',
            '--no-dynamic-linker',
            '-z',
            'defs',
            '-T',
            script,
            '-e',
            args.entry,
            '-o',
            elf,
            *bindings,
            refs,
            *inputs,
        ],
        check=True,
    )
    convert(args, elf, modules, delayed)


if __name__ == '__main__':
    try:
        main()
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode)
