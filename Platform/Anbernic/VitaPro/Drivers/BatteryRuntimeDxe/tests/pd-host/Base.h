// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Host stand-in for EDK2's Base.h: only what UsbPd.c uses. */
#ifndef HOST_BASE_H_
#define HOST_BASE_H_
#include <stdint.h>
#include <stddef.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef unsigned char BOOLEAN;
typedef int8_t INT8;
typedef char CHAR8;
#define VOID void
#define CONST const
#define STATIC static
#define IN
#define OUT
#define TRUE 1
#define FALSE 0
#ifndef NULL
#define NULL ((void *)0)
#endif
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
