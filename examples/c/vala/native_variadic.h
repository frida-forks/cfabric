#ifndef CFABRIC_VALA_NATIVE_VARIADIC_H
#define CFABRIC_VALA_NATIVE_VARIADIC_H

#include <stdarg.h>
#include <stdint.h>

int demo_variadic_read_tail(va_list args);
int demo_variadic_format_integer(const char *format, va_list args);
int demo_variadic_call_vala(void);
int demo_variadic_c_packed(int a, int b, int c, int d, int e, int f, int g, int h,
                          double p, double q, double r, double s, double t, double u, double v, double w,
                          int8_t marker, uint16_t count, float fraction, int first, int middle, int last, ...);

#endif
