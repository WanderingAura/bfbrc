#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

typedef float f32;
typedef double f64;
typedef u32 b32;
typedef u64 b64;

#define ARRAY_LEN(arr) (sizeof(arr)/sizeof((arr)[0]))

#define GIGA 1'000'000'000

u64 GetFileSize(const char* name);