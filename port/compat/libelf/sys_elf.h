/* make Homebrew's libelf use the glibc elf.h that perf uses */
#include <elf.h>
#define __LIBELF64 1
#define __LIBELF_SYMBOL_VERSIONS 1
#define __libelf_u64_t uint64_t
#define __libelf_i64_t int64_t
#define __libelf_u32_t uint32_t
#define __libelf_i32_t int32_t
#define __libelf_u16_t uint16_t
#define __libelf_i16_t int16_t
