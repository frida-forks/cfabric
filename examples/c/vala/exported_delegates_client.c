#include "delegate_demo.h"
#include <stdio.h>
#include <stdlib.h>

static int released;

static int transform(int number, void *target, double scale) {
    return (int)(number * scale) + *(int *)target;
}

static void release(void *target) {
    released++;
    free(target);
}

static int double_it(int number) {
    return number * 2;
}

int main(void) {
    GError *error = NULL;
    void *target = NULL;
    void (*destroy)(void *) = NULL;
    DelegateDemoTransform result = delegate_demo_make(-1, &target, &destroy, &error);
    if (result || target || destroy || !g_error_matches(error, DELEGATE_DEMO_ERROR, DELEGATE_DEMO_ERROR_BAD_OFFSET)) {
        return 1;
    }
    g_clear_error(&error);

    result = delegate_demo_make(2, &target, &destroy, &error);
    if (error || !result || !target || !destroy || result(20, target, 2.0) != 42 ||
        delegate_demo_call(result, target, 20) != 42) {
        return 2;
    }
    destroy(target);

    int *offset = malloc(sizeof(*offset));
    if (!offset) {
        return 3;
    }
    *offset = 2;
    delegate_demo_save(transform, offset, release);
    if (released || delegate_demo_call_saved(20) != 42 || delegate_demo_call_plain(double_it) != 84) {
        return 4;
    }
    DelegateDemoTransform borrowed = delegate_demo_view_saved(FALSE, &target, &error);
    if (error || !borrowed || !target || borrowed(20, target, 2.0) != 42 || released) {
        return 6;
    }
    if (!delegate_demo_view_saved(FALSE, NULL, &error) || error ||
        delegate_demo_view_saved(TRUE, NULL, &error) ||
        !g_error_matches(error, DELEGATE_DEMO_ERROR, DELEGATE_DEMO_ERROR_BAD_OFFSET)) {
        return 7;
    }
    g_clear_error(&error);
    delegate_demo_clear();
    if (released != 1 || delegate_demo_call_saved(20) != -1 ||
        delegate_demo_view_saved(FALSE, &target, &error) || error || target) {
        return 5;
    }
    puts("exported delegates: 42");
    return 0;
}
