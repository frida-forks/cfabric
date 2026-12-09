#ifndef CFABRIC_VALA_NATIVE_VARIADIC_H
#define CFABRIC_VALA_NATIVE_VARIADIC_H

#include <stdarg.h>

int demo_variadic_read_tail(va_list args);
int demo_variadic_format_integer(const char *format, va_list args);
int demo_variadic_call_vala(void);

#endif
