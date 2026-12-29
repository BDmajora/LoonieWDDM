/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A swap chain that failed once is used again, one that keeps failing is seldom tried
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include "../../../dll/directx/wine/ddraw/chain_retry.h"

static unsigned checks, failures;
#define HOST_CHECK_MSG(e, ...) do { ++checks; if (!(e)) { ++failures; fprintf(stderr, "%s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* Pictures that are copied before the chain is tried again */
static unsigned Copied(DDrawChainRetry &Retry)
{
    unsigned Count = 0;

    while (Count < 1000 && !Retry.MayTry())
        Count++;
    return Count;
}

int main()
{
    DDrawChainRetry Retry;
    unsigned Expected = 1, Index;

    HOST_CHECK_MSG(Retry.Works() && Copied(Retry) == 0, "a new chain is used at once");
    for (Index = 0; Index < 12; Index++)
    {
        unsigned Count;

        Retry.Failed();
        HOST_CHECK_MSG(!Retry.Works(), "failure %u: the chain does not count as working", Index);
        Count = Copied(Retry);
        HOST_CHECK_MSG(Count == Expected, "failure %u: %u pictures are copied, expected %u", Index, Count, Expected);
        HOST_CHECK_MSG(!Retry.Works(), "failure %u: a chain that was not tried yet does not count as working", Index);
        if (Expected < DDrawChainRetry::LongestPause)
            Expected *= 2;
    }
    Retry.Worked();
    HOST_CHECK_MSG(Retry.Works() && Copied(Retry) == 0, "a chain that worked again is used for each picture");
    Retry.Failed();
    HOST_CHECK_MSG(Copied(Retry) == 1, "earlier failures are forgotten once the chain worked");
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
