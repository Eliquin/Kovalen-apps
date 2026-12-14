/*
 * host_main.c - KovalenChess: the chess and card self-tests on the host
 * (Linux), for `make host-test-kovalenchess` under ASan and UBSan. Not
 * part of the app.
 */
#include <stdio.h>

#include "cards.h"

int main(void)
{
    int failed = chess_selftest() + kchess_selftest();
    printf("kovalenchess host selftest: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
