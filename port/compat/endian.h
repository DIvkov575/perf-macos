#pragma once
#include <machine/endian.h>
#include <libkern/OSByteOrder.h>
#ifndef __BYTE_ORDER
#define __LITTLE_ENDIAN 1234
#define __BIG_ENDIAN 4321
#define __BYTE_ORDER __LITTLE_ENDIAN
#endif
#define htole16(x) (x)
#define htole32(x) (x)
#define htole64(x) (x)
#define le16toh(x) (x)
#define le32toh(x) (x)
#define le64toh(x) (x)
#define htobe16(x) OSSwapInt16(x)
#define htobe32(x) OSSwapInt32(x)
#define htobe64(x) OSSwapInt64(x)
#define be16toh(x) OSSwapInt16(x)
#define be32toh(x) OSSwapInt32(x)
#define be64toh(x) OSSwapInt64(x)
