/*
 * Value-preserving re-declarations: tentative definitions, repeated
 * declarations of the same object, and legal shadowing.
 *
 * These are valid C99 forms that used to be miscompiled or silently accepted
 * with the wrong definition winning.  Output is deterministic so the
 * differential runner can compare it against clang.
 */
#include <stdio.h>

/* Tentative definition followed by the initialized definition, and the
 * reverse order.  Both refer to the same object and the initializer wins. */
int after_init;
int after_init = 3;

int before_init = 7;
int before_init;

/* File-scope static objects have the same tentative-definition rule. */
static int static_object;
static int static_object = 5;

/* An incomplete array tentative definition completed later. */
int completed_array[];
int completed_array[3] = { 11, 22, 33 };

/* An extern declaration and the definition in the same translation unit. */
extern int external_object;
int external_object = 9;

/* A prototype and its definition. */
int add_one(int);
int add_one(int value) { return value + 1; }

struct bits {
    unsigned low  : 3;
    unsigned high : 5;
};

enum color { RED = 1, GREEN = 2, BLUE = 4 };

int main(void) {
    int outer = 1;
    {
        int outer = 2;              /* legal shadowing */
        printf("shadow:%d\n", outer);
    }
    for (int i = 0; i < 1; i++) {
        int i = 6;                  /* the body is a nested scope */
        printf("for:%d\n", i);
    }

    int loop_value = 8;             /* the for init is its own scope too */
    for (int loop_value = 0; loop_value < 1; loop_value++) {
        int loop_value = 9;
        printf("for-outer:%d\n", loop_value);
    }
    printf("for-value:%d\n", loop_value);

    struct bits b = { 5, 17 };
    printf("tentative:%d %d %d %d\n", after_init, before_init, static_object,
           external_object);
    printf("array:%d %d %d %zu\n", completed_array[0], completed_array[1],
           completed_array[2], sizeof(completed_array));
    printf("call:%d\n", add_one(41));
    printf("scope:%d\n", outer);
    printf("bits:%u %u %zu\n", b.low, b.high, sizeof(struct bits));
    printf("enum:%d\n", RED | GREEN | BLUE);
    return 0;
}
