/*
 * host_main.c - Chess for Kovalen: chess_selftest() on the host (Linux),
 * for `make host-test-chess` under ASan and UBSan. Not part of the app.
 */
#include <stdio.h>

#include "chess.h"

int main(void)
{
    int failed = chess_selftest();
    printf("chess host selftest: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
