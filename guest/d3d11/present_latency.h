#ifndef MIME_D3D11_PRESENT_LATENCY_H
#define MIME_D3D11_PRESENT_LATENCY_H

#define D11_VSYNC_LOW_LATENCY_ENV "MIME_D3D11_VSYNC_LOW_LATENCY"
#define D11_DEFAULT_DEVICE_FRAME_LATENCY 3u

static inline bool D11VsyncLowLatencyEnabled(const char *value, unsigned length)
{
    return length == 1 && value[0] == '1';
}

/* A zero stored request denotes an untouched device. Public DXGI reports the
 * usual default. A successful app Set(0) stores 3, not this sentinel. */
static inline unsigned D11DeviceFrameLatency(unsigned request)
{
    return request ? request : D11_DEFAULT_DEVICE_FRAME_LATENCY;
}

/* Keep a waitable object's contract and any explicit app request. The opt-in
 * only shortens the internal wait budget of an ordinary windowed Present(1). */
static inline unsigned D11WindowFrameLatency(unsigned request, unsigned chain_latency, bool waitable,
                                             bool opt_in, bool exclusive, unsigned interval, unsigned flags)
{
    if (waitable)
        return chain_latency;
    if (!request && opt_in && !exclusive && interval == 1 && !flags)
        return 1;
    return D11DeviceFrameLatency(request);
}

#endif
