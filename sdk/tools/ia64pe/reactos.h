/* SPDX-License-Identifier: GPL-3.0-or-later WITH GCC-exception-3.1 */

#undef LONG_TYPE_SIZE
#define LONG_TYPE_SIZE 32
#undef LONG_DOUBLE_TYPE_SIZE
#define LONG_DOUBLE_TYPE_SIZE 64
#undef SIZE_TYPE
#define SIZE_TYPE "long long unsigned int"
#undef PTRDIFF_TYPE
#define PTRDIFF_TYPE "long long int"
#undef WCHAR_TYPE
#define WCHAR_TYPE "short unsigned int"
#undef WCHAR_TYPE_SIZE
#define WCHAR_TYPE_SIZE 16
#undef WINT_TYPE
#define WINT_TYPE "short unsigned int"
#undef STDINT_LONG32
#define STDINT_LONG32 0

#undef TARGET_MS_BITFIELD_LAYOUT_P
#define TARGET_MS_BITFIELD_LAYOUT_P hook_bool_const_tree_true

#undef TARGET_OS_CPP_BUILTINS
#define TARGET_OS_CPP_BUILTINS()  \
    do {                          \
        builtin_define("_WIN32"); \
        builtin_define("_WIN64"); \
        builtin_define("_M_IA64=1"); \
        builtin_define("_IA64_"); \
    } while (0)

/* Windows COM slots hold a pointer to a function descriptor. The IA-64
   ELF ABI normally places the entry point and GP directly in the slot. */
#undef TARGET_VTABLE_USES_DESCRIPTORS
#define TARGET_VTABLE_USES_DESCRIPTORS 0
