#include "util.h"

#include <errno.h>
#include <sys/wait.h>

void cf_write_zeros(FILE *out, uint64_t count) {
    static const unsigned char zeros[256];
    while (count) {
        size_t chunk = count < sizeof(zeros) ? (size_t)count : sizeof(zeros);
        if (fwrite(zeros, 1, chunk, out) != chunk) return;
        count -= chunk;
    }
}

bool cf_write_file(const char *path, const void *data, size_t size) {
    FILE *out = fopen(path, "wb");
    if (!out) return false;
    if (size && (fwrite(data, 1, size, out) != size || ferror(out))) {
        int error = errno;
        fclose(out);
        errno = error;
        return false;
    }
    return fclose(out) == 0;
}

bool cf_wait_child(pid_t pid) {
    int status;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited > 0 && status == 0;
}
