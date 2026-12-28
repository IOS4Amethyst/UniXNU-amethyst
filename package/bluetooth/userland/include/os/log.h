/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Declarations written for this board: only what BlueTool.c and Type0.c call, so both build without an Apple SDK. */
#pragma once
#include <stdint.h>
typedef struct os_log_s *os_log_t;
os_log_t os_log_create(const char *, const char *);
_Bool os_log_type_enabled(os_log_t, uint8_t);
void _os_log_impl(void *, os_log_t, uint8_t, const char *, uint8_t *, uint32_t);
extern char __dso_handle;
#define os_log(log, format, ...) do { \
    os_log_t _log = (log); \
    if (os_log_type_enabled(_log, 0)) { \
        static const char _format[] __attribute__((section("__TEXT,__oslogstring,cstring_literals"))) = format; \
        uint8_t _buffer[__builtin_os_log_format_buffer_size(format, ##__VA_ARGS__)]; \
        _os_log_impl(&__dso_handle, _log, 0, _format, (uint8_t *)__builtin_os_log_format(_buffer, format, ##__VA_ARGS__), \
                     (uint32_t)sizeof _buffer); \
    } \
} while (0)
