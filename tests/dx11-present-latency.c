/* Standalone tests for the production DXGI frame latency selection policy. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "../guest/d3d11/present_latency.h"

static void environment(void)
{
    assert(D11VsyncLowLatencyEnabled("1", 1));
    assert(!D11VsyncLowLatencyEnabled(nullptr, 0));
    assert(!D11VsyncLowLatencyEnabled("0", 1));
    assert(!D11VsyncLowLatencyEnabled("01", 2));
    assert(!D11VsyncLowLatencyEnabled("true", 4));
    assert(!D11VsyncLowLatencyEnabled("1 ", 2));
}

static void scope_tests(void)
{
    assert(D11DeviceFrameLatency(0) == 3);
    assert(D11WindowFrameLatency(0, 1, false, false, false, 1, 0) == 3);
    assert(D11WindowFrameLatency(0, 1, false, true, false, 1, 0) == 1);
    assert(D11WindowFrameLatency(0, 1, false, true, true, 1, 0) == 3); /* exclusive */
    assert(D11WindowFrameLatency(0, 1, false, true, false, 0, 0) == 3); /* uncapped Present */
    assert(D11WindowFrameLatency(0, 1, false, true, false, 2, 0) == 3);
    assert(D11WindowFrameLatency(0, 1, false, true, false, 4, 0) == 3);
    assert(D11WindowFrameLatency(0, 1, false, true, false, 1, 8) == 3); /* DO_NOT_WAIT */
    assert(D11WindowFrameLatency(0, 4, true, true, false, 1, 0) == 4);
    assert(D11WindowFrameLatency(0, 2, true, false, false, 1, 0) == 2);
    /* A successful app Set(0) is an explicit reset to the normal default. */
    assert(D11WindowFrameLatency(D11DeviceFrameLatency(0), 1, false, true, false, 1, 0) == 3);
    for (unsigned request = 1; request <= 16; request++) {
        assert(D11DeviceFrameLatency(request) == request);
        for (unsigned interval = 0; interval <= 4; interval++) {
            assert(D11WindowFrameLatency(request, 1, false, true, false, interval, 0) == request);
            assert(D11WindowFrameLatency(request, 2, true, true, false, interval, 0) == 2);
        }
    }
}

int main(void)
{
    environment();
    scope_tests();
    puts("DX11 per-game VSync latency policy PASS");
}
