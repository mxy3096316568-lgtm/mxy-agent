/*
 * compat.h —— 编译兼容层
 *
 * 为什么需要这个文件：
 *
 * Termux 的头文件是给 clang 写的。里面有些东西依赖 clang 的内建函数和
 * 特殊的 include 链（比如 limits.h 用 #include_next 从 clang 的内置头取
 * INT_MAX，而 sysroot 里根本没有 bits/limits.h）。
 *
 * tcc 只有 2 MB，没有这些内建函数，所以在 Termux 上编译会报：
 *     INT_MAX undeclared
 *     unresolved reference to '__builtin_nanf'
 *
 * 这里把这些补上。全部用 #ifndef 保护，所以在头文件完整的环境
 * （比如桌面 Linux 上的 gcc/clang）不会有任何影响。
 */

#ifndef MXY_COMPAT_H
#define MXY_COMPAT_H

/*
 * 注意：这里不 include <limits.h>。
 * Termux 的 limits.h 用 #include_next 从 clang 内置头取定义，
 * tcc 环境下会失败。我们在下面直接补宏，用 #ifndef 保护。
 * （各 .c 文件里自己 include 了 limits.h，那边的保护会生效）
 */

/* ---------- limits.h 里可能缺的 ---------- */

#ifndef INT_MAX
#define INT_MAX 2147483647
#endif

#ifndef INT_MIN
#define INT_MIN (-INT_MAX - 1)
#endif

#ifndef UINT_MAX
#define UINT_MAX 4294967295U
#endif

#ifndef LONG_MAX
#define LONG_MAX 9223372036854775807L
#endif

#ifndef CHAR_BIT
#define CHAR_BIT 8
#endif

/* ---------- clang/gcc 内建函数（tcc 没有） ---------- */

#if !defined(__GNUC__) || defined(__TINYC__)
/* 非 GCC 系编译器（比如 tcc）：手工实现这些内建 */

#ifndef __builtin_nanf
#define __builtin_nanf(x) (0.0f / 0.0f)
#endif
#ifndef __builtin_nan
#define __builtin_nan(x) (0.0 / 0.0)
#endif
#ifndef __builtin_isnan
#define __builtin_isnan(x) ((x) != (x))
#endif
#ifndef __builtin_isinf
#define __builtin_isinf(x) ((x) > 1e308 || (x) < -1e308)
#endif
#ifndef __builtin_object_size
#define __builtin_object_size(p, t) ((unsigned long)-1)
#endif

/*
 * fortify 包装：透传到底层 libc 函数。
 * 注意别写回 __builtin_memcpy 之类——那些正是 tcc 没有的名字。
 * （当头部已经用宏把 memcpy 指过来时，宏展开不会自己吃自己，
 *   调用会落到底层函数上。）
 */
#ifndef __builtin___memcpy_chk
#define __builtin___memcpy_chk(d, s, n, z)      memcpy((d), (s), (n))
#endif
#ifndef __builtin___memmove_chk
#define __builtin___memmove_chk(d, s, n, z)     memmove((d), (s), (n))
#endif
#ifndef __builtin___memset_chk
#define __builtin___memset_chk(d, c, n, z)      memset((d), (c), (n))
#endif
#ifndef __builtin___strcpy_chk
#define __builtin___strcpy_chk(d, s, z)         strcpy((d), (s))
#endif
#ifndef __builtin___strncpy_chk
#define __builtin___strncpy_chk(d, s, n, z)     strncpy((d), (s), (n))
#endif
#ifndef __builtin___strcat_chk
#define __builtin___strcat_chk(d, s, z)         strcat((d), (s))
#endif
#ifndef __builtin___sprintf_chk
#define __builtin___sprintf_chk(s, f, l, fmt, ...) \
    sprintf((s), (fmt), __VA_ARGS__)
#endif
#ifndef __builtin___snprintf_chk
#define __builtin___snprintf_chk(s, n, f, l, fmt, ...) \
    snprintf((s), (n), (fmt), __VA_ARGS__)
#endif

/* 网络头文件（endian.h）会用到字节序内建；tcc 没有，手写一套。 */
#define __builtin_bswap16(x) ((unsigned short)( \
    (((unsigned short)(x) & 0x00ffu) << 8) | \
    (((unsigned short)(x) & 0xff00u) >> 8)))

#define __builtin_bswap32(x) ((unsigned int)( \
    (((unsigned int)(x) & 0x000000ffu) << 24) | \
    (((unsigned int)(x) & 0x0000ff00u) << 8)  | \
    (((unsigned int)(x) & 0x00ff0000u) >> 8)  | \
    (((unsigned int)(x) & 0xff000000u) >> 24)))

#define __builtin_bswap64(x) ((unsigned long long)( \
    (((unsigned long long)(x) & 0x00000000000000ffULL) << 56) | \
    (((unsigned long long)(x) & 0x000000000000ff00ULL) << 40) | \
    (((unsigned long long)(x) & 0x0000000000ff0000ULL) << 24) | \
    (((unsigned long long)(x) & 0x00000000ff000000ULL) << 8)  | \
    (((unsigned long long)(x) & 0x000000ff00000000ULL) >> 8)  | \
    (((unsigned long long)(x) & 0x0000ff0000000000ULL) >> 24) | \
    (((unsigned long long)(x) & 0x00ff000000000000ULL) >> 40) | \
    (((unsigned long long)(x) & 0xff00000000000000ULL) >> 56)))

#endif /* !__GNUC__ */

#endif /* MXY_COMPAT_H */
