#include <stdio.h>
#include <stdint.h>

/* Memory orders as the compiler builtins see them (<stdatomic.h> constants). */
#define MO_RELAXED 0
#define MO_ACQUIRE 2
#define MO_RELEASE 3
#define MO_SEQ_CST 5

int main(void) {
    int x = 5;
    int o1 = __atomic_fetch_add(&x, 3, MO_SEQ_CST);
    int e  = 8;
    int ok = __atomic_compare_exchange_n(&x, &e, 100, 0, MO_SEQ_CST, MO_SEQ_CST);
    int o2 = __atomic_exchange_n(&x, 7, MO_SEQ_CST);
    int o3 = __atomic_fetch_and(&x, 3, MO_SEQ_CST);
    int o4 = __atomic_fetch_or(&x, 8, MO_SEQ_CST);
    int o5 = __atomic_fetch_xor(&x, 1, MO_SEQ_CST);
    __atomic_store_n(&x, 42, MO_RELEASE);
    int l  = __atomic_load_n(&x, MO_ACQUIRE);
    int e2 = 7;
    int ok2 = __atomic_compare_exchange_n(&x, &e2, 9, 0, MO_SEQ_CST, MO_SEQ_CST);

    long a = 10;
    long oa = __atomic_fetch_add(&a, 5, MO_SEQ_CST);

    unsigned char c = 200;
    unsigned char oc = __atomic_fetch_add(&c, 10, MO_SEQ_CST);
    unsigned short s = 1000;
    unsigned short os = __atomic_fetch_add(&s, 500, MO_SEQ_CST);

    int v = 1, *p = &v, *q = &x;
    int *op = __atomic_exchange_n(&p, q, MO_SEQ_CST);
    __atomic_thread_fence(MO_SEQ_CST);

    printf("%d %d %d %d %d %d %d %d %d %d\n",
           o1, ok, o2, o3, o4, o5, l, ok2, e2, x);
    printf("%ld %ld %u %u %u %u %d %d\n",
           oa, a, (unsigned)oc, (unsigned)c, (unsigned)os, (unsigned)s,
           op == &v, p == q);
    return 0;
}
