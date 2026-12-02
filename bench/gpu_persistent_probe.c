/* Regression probe: one persistent kernel, one submitted job. */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) return NULL;
    b[n] = '\0'; fclose(f); return b;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    char *src = slurp(argv[1]);
    if (!src) return 2;
    if (gpu_probe_persistent_start(src, 1, 1024, 4096) != 0) { printf("start ERR %s\n", cf_last_error()); return 1; }
    uint64_t args[256] = {0}; args[0] = 3; args[1] = 4;
    int rc = gpu_probe_persistent_submit(0, args, NULL, 0);
    if (rc == 0) rc = gpu_probe_persistent_wait(0, args, NULL, 0);
    printf("persistent rc=%d result=%llu err=%s\n", rc,
           (unsigned long long)args[255], cf_last_error());
    gpu_probe_persistent_stop();
    free(src);
    return rc;
}
