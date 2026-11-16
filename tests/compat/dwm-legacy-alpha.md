# Legacy DXGI window alpha

Build `dwm-legacy-alpha.c` for x64 and x86 with kernel32, user32, gdi32,
dwmapi and d3d11. It runs only its own test windows and exits within 15 seconds.
Capture the real host desktop after each `PHASE` line (within the 1800 ms hold).

A green background window (RGB 0, 180, 90) surrounds a smaller layered window
whose legacy DISCARD swapchain presents all-zero RGBA pixels.

- `opaque`: center black, green border.
- `transparent`: center green, matching the border after DWM alpha is enabled.
- `disabled`: center black again after DWM alpha is disabled on the same window.

Check the screenshots, not only the executable's exit status. Before the fix,
all three centers were black despite successful API return values. Retain the
opaque controls: simply making every swapchain transparent would fail them.
The transition also requires recreating an existing Vulkan swapchain, rather
than only considering alpha at the first Present.

The test concerns the modern DWM alpha behavior, not a blurred glass effect.
References: Microsoft DwmEnableBlurBehindWindow and Qt qtbase v6.2.2
src/gui/rhi/qrhid3d11.cpp (legacy swapchain alpha path).
