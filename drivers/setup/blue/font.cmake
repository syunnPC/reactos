# SPDX-License-Identifier: GPL-2.0-or-later
# GNU Unifont 16.0.04, unifont_jp.hex (https://unifoundry.com/unifont/)
# Copyright Roman Czyborra, Paul Hardy and the GNU Unifont contributors.
# GPL-2.0-or-later WITH Font-exception-2.0. The JIS X 0213 glyphs from
# jiskan16-plane00.hex and jiskan16-plane02.hex are public domain.

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/unifont_jp.hex" glyphs)
file(WRITE "${OUTPUT}" "static const BLUE_GLYPH BlueGlyphs[] = {\n")
foreach(glyph IN LISTS glyphs)
    string(REPLACE ":" ";" fields "${glyph}")
    list(GET fields 0 code)
    list(GET fields 1 bits)
    string(LENGTH "${bits}" length)
    if(length EQUAL 64)
        set(wide 1)
    else()
        set(wide 0)
    endif()
    string(REGEX REPLACE "(..)" "\\\\x\\1" bytes "${bits}")
    string(APPEND data "{0x${code}, ${wide}, \"${bytes}\"},\n")
    string(LENGTH "${data}" size)
    if(size GREATER 16384)
        file(APPEND "${OUTPUT}" "${data}")
        set(data "")
    endif()
endforeach()
file(APPEND "${OUTPUT}" "${data}};\n")

file(READ "${OEM_FONT}" oem HEX)
string(REGEX REPLACE "(..)" "0x\\1," oem "${oem}")
file(APPEND "${OUTPUT}" "static const UCHAR BlueOemFont[] = {${oem}};\n")
