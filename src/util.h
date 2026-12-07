#ifndef CF_UTIL_H
#define CF_UTIL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

void cf_write_zeros(FILE *out, uint64_t count);

/* Reap the selected child (or any child for pid -1) and report a clean exit. */
bool cf_wait_child(pid_t pid);

#endif
