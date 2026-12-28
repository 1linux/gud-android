/* SPDX-License-Identifier: MIT */
/* Stand-in for <linux/types.h> on systems without it, just enough for gud.h. */
#ifndef GUD_COMPAT_LINUX_TYPES_H
#define GUD_COMPAT_LINUX_TYPES_H
#include <stdint.h>
typedef uint8_t __u8;
typedef uint16_t __le16;
typedef uint32_t __le32;
typedef uint64_t __le64;
#endif
