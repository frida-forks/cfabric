#include <stdio.h>
#include "helper_inc.h"

#define SCALE_FACTOR 4
#ifdef USE_BONUS
#define BONUS_VAL 100
#else
#define BONUS_VAL 50
#endif

static int g_table[4] = { 10, 20, 30, 40 };
static int g_counter = 7;
static char g_msg[] = "CFabric";

int main(void) {
    int sum = g_counter + BONUS_VAL + HELPER_MAGIC;
    for (int i = 0; i < 4; i++) {
        sum += g_table[i] * SCALE_FACTOR;
    }
    printf("%s %d %d\n", g_msg, sum, helper_add(12, 30));
    return 0;
}
