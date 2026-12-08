/* Driver for tigr_pong.c's invariant self-test, compiled by clang (not CFabric)
 * so `make test` can assert the cart's layout and motion properties:
 *   clang -Iexamples/c/tigr -DPONG_SELFTEST -o check examples/c/tigr/tigr_pong_check.c
 */
#define TIGR_HEADLESS
#include "tigr.h"
#include "tigr_pong.c"
