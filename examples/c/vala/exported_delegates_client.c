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

static int check_references(void) {
    int *offset = malloc(sizeof(*offset));
    if (!offset) return 8;
    *offset = 1;
    DelegateDemoTransform callback = transform;
    void *target = offset;
    void (*destroy)(void *) = release;
    GError *error = NULL;
    int before = released;

    delegate_demo_replace(&callback, &target, &destroy, 0, &error);
    if (error || callback != transform || target != offset || destroy != release || released != before) return 9;
    delegate_demo_replace(&callback, &target, &destroy, -2, &error);
    if (!g_error_matches(error, DELEGATE_DEMO_ERROR, DELEGATE_DEMO_ERROR_BAD_OFFSET) ||
        released != before + 1 || !callback || callback(20, target, 2.0) != 38) return 10;
    g_clear_error(&error);

    if (delegate_demo_replace_alias(&callback, &target, &destroy, &callback, &target, &destroy, 2) != 42 ||
        !callback || callback(20, target, 2.0) != 42 || !destroy) return 11;
    delegate_demo_make_out(&callback, &target, &destroy, -2, &error);
    if (!g_error_matches(error, DELEGATE_DEMO_ERROR, DELEGATE_DEMO_ERROR_BAD_OFFSET) ||
        !callback || callback(20, target, 2.0) != 42 || !destroy) return 12;
    g_clear_error(&error);
    destroy(target);

    delegate_demo_make_out(&callback, &target, &destroy, 2, &error);
    if (error || !callback || !destroy || callback(20, target, 2.0) != 42) return 13;
    DelegateDemoTransform old_callback = callback;
    void *old_target = target;
    void (*old_destroy)(void *) = destroy;
    delegate_demo_replace(&callback, &target, &destroy, 0, &error);
    if (error || callback != old_callback || target != old_target || destroy != old_destroy) return 16;
    destroy(target);
    delegate_demo_make_out(NULL, NULL, NULL, 2, &error);
    return error ? 14 : 0;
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
#ifdef VALAC_WORKAROUND
    /* valac 0.56.19 writes to result_target even though GIR marks it optional. */
    void **ignored_target = &target;
#else
    void **ignored_target = NULL;
#endif
    if (!delegate_demo_view_saved(FALSE, ignored_target, &error) || error ||
        delegate_demo_view_saved(TRUE, NULL, &error) ||
        !g_error_matches(error, DELEGATE_DEMO_ERROR, DELEGATE_DEMO_ERROR_BAD_OFFSET)) {
        return 7;
    }
    g_clear_error(&error);
    int stack_offset = 1;
    void *prior_target = &stack_offset, *view_target = NULL;
    DelegateDemoTransform prior = transform, view = NULL;
    if (delegate_demo_borrow_saved(&view, &view_target, &prior, &prior_target) != 41 ||
        !view || view(20, view_target, 2.0) != 42 || !prior || prior(20, prior_target, 2.0) != 42 ||
        delegate_demo_borrow_saved(NULL, NULL, &prior, &prior_target) != 42 || released) {
        return 15;
    }
    delegate_demo_clear();
    if (released != 1 || delegate_demo_call_saved(20) != -1 ||
        delegate_demo_view_saved(FALSE, &target, &error) || error || target) {
        return 5;
    }
    int status = check_references();
    if (status) return status;
    puts("exported delegates: 42");
    return 0;
}
