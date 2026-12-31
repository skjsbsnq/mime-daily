#!/usr/bin/env python3
"""Build independent compatibility regressions; never restart a user's Mime VM."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CASES = {
    "batch25-mapped-writeback": ["kernel32"],
    "batch25-mapped-file-capacity": ["kernel32"],
    "fastmutex-terminate-wb": ["kernel32", "advapi32", "msvcrt"],
    "batch26b-wow64-ktm": ["kernel32", "ntdll", "ktmw32"],
    "batch29-appuri": ["kernel32", "ntdll", "ole32", "combase", "shell32", "shcore", "xmllite", "bcrypt", "winhttp",
                       "advapi32"],
    "contended-heap": ["kernel32"],
    "srw-condvar-herd": ["kernel32"],
    "wsi-alpha-contract": ["kernel32", "user32", "vulkan-1"],
    "batch28-wddm": ["kernel32", "user32", "gdi32", "dxgi", "msvcrt"],
    "batch28-kmt": ["kernel32", "gdi32", "win32u", "msvcrt"],
    "batch28-vulkan-owner": ["kernel32", "msvcrt"],
    "batch28-dcomp": ["kernel32", "user32", "dxgi", "d3d11", "dcomp", "win32u", "msvcrt"],
    "win32k-lockdown-contract": ["kernel32", "user32", "gdi32"],
    "batch28-opaque-present": ["kernel32", "user32", "gdi32", "win32u", "msvcrt"],
    "batch19-local-rpc": ["kernel32", "advapi32", "ntdll", "rpcrt4", "ncrypt", "bcrypt", "msvcrt"],
    "u5-service-contracts": ["kernel32", "advapi32", "rpcrt4", "wintrust", "bcrypt", "msvcrt"],
    "u5-message-window": ["kernel32", "user32"],
    "b1-contract": ["kernel32", "advapi32", "cfgmgr32", "ntdll"],
    "b2-contract": ["kernel32", "advapi32", "msvcrt"],
    "b1-wait-contract": ["kernel32", "ntdll", "winmm", "msvcrt"],
    "b1-d3d9-layout-contract": ["kernel32", "user32", "gdi32", "d3d9", "d3dcompiler_47", "msvcrt"],
    "b1-d3d12-contract": ["kernel32", "user32", "dxgi", "d3d12", "msvcrt"],
    "keyed-event-rendezvous": ["kernel32", "ntdll"],
    "game-timer-contract": ["kernel32", "ntdll", "winmm", "msvcrt"],
    "wsi-mailbox-lifecycle": ["kernel32", "user32", "d3d11", "dxgi"],
    "batch17-nlm-contract": ["kernel32", "advapi32", "ole32", "oleaut32", "ws2_32", "iphlpapi", "user32", "msvcrt"],
    "batch17-nlm-user-contract": ["kernel32", "ole32", "oleaut32", "msvcrt"],
    "batch17-dns-contract": ["kernel32", "advapi32", "user32", "msvcrt"],
    "batch17-dns-user-contract": ["kernel32", "msvcrt"],
    "batch16-authz-contract": ["kernel32", "advapi32", "authz", "ntdll"],
    "batch16-samr-contract": ["kernel32", "advapi32", "rpcrt4", "ntdll", "msvcrt"],
    "batch16-lsa-contract": ["kernel32", "advapi32", "rpcrt4", "ntdll", "msvcrt"],
    "batch16-sspi-contract": ["kernel32", "advapi32", "rpcrt4", "ntdll", "msvcrt"],
    "batch16-service-security": ["kernel32", "advapi32", "ntdll"],
    "batch14-storage-contract": ["kernel32", "ntdll"],
    "batch14-fileinfo-contract": ["kernel32", "ntdll"],
    "batch9f-harderror-box": ["kernel32", "user32", "advapi32", "msvcrt"],
    "batch9d-zip-names": ["kernel32", "shell32", "ole32", "shlwapi", "advapi32", "msvcrt"],
    "batch9d-pidl-contract": ["kernel32", "shell32", "ole32", "msvcrt"],
    "batch9d-actxprxy-contract": ["kernel32", "user32", "ole32", "shell32", "advapi32"],
    "batch9c-agile-reference-contract": ["kernel32", "user32", "combase", "ole32", "ntdll"],
    "batch9c-feclient-contract": ["kernel32", "ntdll"],
    "batch9c-registry-tags": ["kernel32", "advapi32", "ntdll"],
    "batch9c-nonagile-contract": ["kernel32", "user32", "combase"],
    "batch9d-mime-database-contract": ["kernel32", "advapi32"],
    "batch9a-runtime-modules": ["kernel32", "combase", "advapi32", "ntdll"],
    "batch9f-alpc-contract": ["kernel32", "ntdll", "user32"],
    "batch9f-worker-contract": ["kernel32", "ntdll"],
    "batch9e-font-cache-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-scaled-alpha-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-menu-class-contract": ["kernel32", "user32"],
    "batch9e-menu-system-contract": ["kernel32", "user32"],
    "batch9e-clipboard-object-contract": ["kernel32", "user32", "gdi32", "win32u"],
    "batch9e-keyboard-device-switch": ["kernel32", "user32", "win32u", "advapi32"],
    "batch9e-menu-matrix-contract": ["kernel32", "user32"],
    "batch9e-pointer-contract": ["kernel32", "user32", "win32u"],
    "batch9e-keyboard-foreground-contract": ["kernel32", "user32", "ntdll", "win32u", "advapi32"],
    "batch9e-font-pixels-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-font-deep-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-cff-contract": ["kernel32", "dwrite"],
    "batch9e-menudrop-contract": ["kernel32", "user32", "ole32"],
    "batch9e-clipboard-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-mdi-menu-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-menu-contract": ["kernel32", "user32", "gdi32", "msvcrt"],
    "batch9e-setpos-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-gamma-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-dpi-hooks-contract": ["kernel32", "user32", "win32u"],
    "batch9e-context-contract": ["kernel32", "user32", "msvcrt", "ntdll"],
    "batch9e-raster-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-font-metrics-contract": ["kernel32", "user32", "gdi32"],
    "batch9e-metadc-contract": ["kernel32", "user32", "gdi32", "win32u"],
    "batch9e-color-contract": ["kernel32", "user32", "gdi32", "win32u", "ntdll"],
    "batch9e-layout-catalog": ["kernel32", "user32", "win32u", "advapi32", "ntdll"],
    "batch9e-layout-contract": ["kernel32", "user32", "win32u", "advapi32"],
    "batch9e-callproc-contract": ["kernel32", "user32"],
    "batch9e-message-contract": ["kernel32", "user32", "ntdll"],
    "batch9e-font-names-contract": ["kernel32", "user32", "gdi32", "win32u"],
    "batch9e-fill-contract": ["kernel32", "user32", "gdi32", "win32u"],
    "batch9e-keyboard-device-contract": ["kernel32", "ntdll", "user32"],
    "batch9e-native-defer-contract": ["kernel32", "user32", "win32u"],
    "batch9e-controls-contract": ["kernel32", "user32", "gdi32", "comctl32", "uxtheme"],
    "batch9e-window-api": ["kernel32", "user32", "ntdll", "win32u"],
    "batch9f-runtime-catalog": ["kernel32", "advapi32", "ntdll"],
    "batch9f-registry-views": ["kernel32", "ntdll", "advapi32"],
    "batch9d-mime-types": ["kernel32", "advapi32"],
    "batch9e-edit-selection": ["kernel32", "user32", "gdi32", "ntdll"],
    "batch9d-chrome": ["kernel32", "user32", "gdi32", "comdlg32", "ole32", "shell32", "uxtheme", "ntdll"],
    "batch9f-topology": ["kernel32", "ntdll", "powrprof"],
    "batch9-wave1": ["kernel32", "user32", "gdi32", "ntdll"],
    "batch9-wave2": ["kernel32", "user32", "gdi32", "ntdll"],
    "batch9-wave3": ["kernel32", "user32", "gdi32", "ntdll"],
    "batch9-wave4-rtl": ["kernel32", "user32", "gdi32", "ntdll"],
    "batch9-wave5-debug": ["kernel32", "ntdll"],
    "batch9e-window-lock": ["kernel32", "user32", "gdi32"],
    "batch9e-defer": ["kernel32", "user32"],
    "batch9f-app-diagnostics": ["kernel32", "combase"],
    "batch9e-metafile": ["kernel32", "gdi32", "gdiplus", "comctl32"],
    "batch12-gdiplus-apartment": ["kernel32", "gdiplus", "ole32"],
    "batch12-cff-font-contract": ["kernel32", "user32", "gdi32"],
    "batch12-journal-sid-contract": ["kernel32", "advapi32"],
    "batch9e-timer": ["kernel32", "user32"],
    "batch9d-extended-import": ["kernel32", "ntdll", "msvcrt"],
    "batch9d-cross-thread-timer": ["kernel32", "user32", "msvcrt"],
    "batch9e-window": ["kernel32", "user32", "gdi32"],
    "batch9c-settings": ["kernel32", "advapi32", "ole32", "msvcrt"],
    "batch9d-mta": ["kernel32", "user32", "ole32", "shell32", "shlwapi", "ntdll"],
    "batch9d-menu": ["kernel32", "user32", "ole32", "shell32", "shlwapi", "ntdll"],
    "batch9d-automation-view": ["kernel32", "ole32", "oleaut32", "shell32", "msvcrt"],
    "batch9f-diagnostics": ["kernel32", "ntdll", "combase"],
    "batch9e-gdi": ["kernel32", "ntdll", "user32", "gdi32", "comctl32"],
    "batch9f-etw-cross": ["kernel32", "advapi32", "ntdll"],
    "batch9f-npfs": ["kernel32", "ntdll"],
    "batch9f-notify": ["kernel32", "ntdll", "advapi32"],
    "batch12-cmp-notify-contract": ["kernel32", "cfgmgr32"],
    "batch9d-dialog": ["kernel32", "user32", "ole32", "shell32", "shlwapi", "ntdll"],
    "batch9g-audio": ["kernel32", "winmm", "ntdll"],
    "batch9b-vbscript-register": ["kernel32", "advapi32"],
    "batch9b-automation": ["kernel32", "ole32", "oleaut32", "advapi32"],
    "batch9d-associations": ["kernel32", "advapi32", "shlwapi", "shell32", "ole32"],
    "batch9c-vault-objects": ["kernel32", "combase"],
    "batch9c-password-vault": ["kernel32", "ntdll", "combase"],
    "batch9c-dpapi-system": ["kernel32", "advapi32", "crypt32", "msvcrt"],
    "batch9c-vault-service-contract": ["kernel32", "ntdll", "vaultcli", "crypt32", "bcrypt", "msvcrt"],
    "batch9c-vault-api": ["kernel32", "vaultcli", "msvcrt"],
    "batch9c-zone-efs-contract": ["kernel32", "ole32", "advapi32", "user32", "msvcrt"],
    "batch9c-cert-contract": ["kernel32", "combase", "ole32", "crypt32", "wininet", "msvcrt"],
    "batch9c-header-order": ["kernel32", "combase", "msvcrt"],
    "batch9c-header-contract": ["kernel32", "combase"],
    "batch9c-typed-headers-matrix": ["kernel32", "combase", "ole32", "msvcrt"],
    "batch9c-http-release": ["kernel32", "combase", "wininet", "msvcrt"],
    "batch9c-cache-zone-contract": ["kernel32", "combase", "ole32", "advapi32", "wininet", "msvcrt"],
    "batch10-hw-and-wer": ["kernel32", "advapi32", "wtsapi32", "ntdll"],
    "batch26c-companions": ["kernel32", "ntdll"],
    "batch9a-async64-contract": ["kernel32", "combase", "ole32", "msvcrt"],
    "batch9b-typelib-snapshot": ["kernel32", "user32", "ole32", "oleaut32", "msvcrt"],
    "batch9d-msi-contract": ["kernel32", "user32", "advapi32", "ole32", "shell32", "msi", "msvcrt"],
    "batch9f-elevate-x86": ["kernel32", "ntdll", "advapi32", "shell32", "msvcrt"],
    "batch9c-registry-backup": ["kernel32", "advapi32", "ntdll"],
    "batch9e-font-instance": ["kernel32", "gdi32", "user32"],
    "batch9f-etw": ["kernel32", "advapi32", "ntdll"],
    "batch9f-etw-full-contract": ["kernel32", "advapi32", "ntdll", "msvcrt"],
    "batch9f-web-diagnostics": ["kernel32", "user32", "combase", "ole32", "wininet", "ws2_32", "msvcrt"],
    "batch9f-wer-contract": ["kernel32", "ntdll", "advapi32", "msvcrt"],
    "batch9f-com-launch": ["kernel32", "ole32", "advapi32", "msvcrt"],
    "batch9f-rpcss-contract": ["kernel32", "ntdll", "ole32", "combase", "advapi32", "msvcrt"],
    "batch9f-tdh": ["kernel32", "advapi32", "msvcrt"],
    "batch9c-http-contract": ["kernel32", "combase"],
    "batch9c-http2-contract": ["kernel32", "ole32", "combase", "crypt32", "wininet", "msvcrt"],
    "batch9c-http": ["kernel32", "combase"],
    "batch9c-client-cert": ["kernel32", "ws2_32", "winhttp", "crypt32", "ncrypt"],
    "batch9c-tls-resume": ["kernel32", "ws2_32", "winhttp", "crypt32"],
    "batch9c-winhttp-order": ["kernel32", "ws2_32", "winhttp"],
    "batch9c-network": ["kernel32", "ws2_32", "winhttp", "crypt32", "iphlpapi"],
    "batch9c-internet-defaults": ["kernel32", "advapi32"],
    "batch9a-winrt": ["kernel32", "combase"],
    "batch8d-cb-pressure": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "d3d11-cbv-subrange-stress": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "batch8d-create-bench": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "batch8d-memory": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "batch8d-perf": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "batch8e-io": ["kernel32", "ntdll", "advapi32"],
    "batch8e-esent": ["kernel32", "esent"],
    "esent-p1": ["kernel32", "esent"],
    "esent-p1-faults": ["kernel32", "ntdll"],
    "batch8d-lazy-blend": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "u3-d3d11-contract": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47", "d3d12"],
    "u3-d3d12-contract": ["kernel32", "d3d12"],
    "u3-vulkan-contract": ["kernel32", "vulkan-1"],
    "vk-descriptor-pool-ids": ["kernel32", "vulkan-1"],
    "u4-kernel-vfs": ["kernel32", "ntdll"],
    "u4-pipe-socket": ["kernel32", "ntdll", "ws2_32"],
    "batch8d-texture": ["kernel32", "d3d11"],
    "batch8c-message": ["kernel32", "user32", "gdi32", "ntdll"],
    "d3d-child-paint": ["kernel32", "user32"],
    "initial-window-layout": ["kernel32", "user32"],
    "batch8b-image": ["kernel32", "ntdll"],
    "batch8a-hidden": ["kernel32", "user32", "comdlg32", "shell32"],
    "batch8a-compat": ["kernel32", "user32", "gdi32", "gdiplus", "ws2_32"],
    "winhttp-tls-protocols": ["kernel32", "ws2_32", "winhttp"],
    "wsarecvmsg": ["kernel32", "ws2_32"],
    "net-epoll-stall-contract": ["kernel32", "ws2_32"],
    "batch13a-alertable-socket": ["kernel32", "ws2_32"],
    "batch13b-tcp-half-close": ["kernel32", "ws2_32", "ntdll"],
    "batch13-connect-and-send": ["kernel32", "ws2_32", "ntdll"],
    "quark-securityguard-wts": ["kernel32", "wtsapi32"],
    "quark-startup-contract": ["kernel32", "ntdll"],
    "batch4-kernel": ["kernel32", "ntdll", "user32"],
    "batch7a-pages": ["kernel32"],
    "batch7b-abi": ["kernel32", "ntdll", "ws2_32"],
    "batch7c-cube": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "batch7d-desktop": ["kernel32", "user32", "comctl32", "shell32", "ntdll"],
    "wait-chain": ["kernel32"],
    "exit-critical-section": ["kernel32", "user32", "shell32"],
    "sparse-file-controls": ["kernel32"],
    "processor-frequency": ["kernel32", "advapi32"],
    "d3d11-fence-vblank": ["kernel32", "d3d11", "dcomp", "dwmapi"],
    "evr-video-buffer": ["kernel32", "mfplat", "evr", "ole32", "dxva2", "d3d9", "user32"],
    "device-class-session": ["kernel32", "cfgmgr32", "setupapi", "wtsapi32"],
    "hlsl-literal-swizzle": ["kernel32", "d3dcompiler_47"],
    "hlsl-resource-fields": ["kernel32", "d3dcompiler_47"],
    "hlsl-cb-dynamic-index": ["kernel32", "ntdll", "d3d11", "d3dcompiler_47"],
    "orpc-sent-message": ["kernel32", "user32", "ole32"],
    "comboex-control": ["kernel32", "user32", "comctl32"],
    "gdiplus-hbitmap-alpha": ["kernel32", "gdiplus", "gdi32"],
    "msi-target-rebase": ["kernel32", "ole32", "msi"],
    "msi-component-catalog": ["kernel32", "advapi32", "msi"],
    "wksta-info-levels": ["kernel32", "netapi32"],
    "wmi-install-license": ["kernel32", "ole32", "oleaut32"],
    "ado-stream": ["kernel32", "ole32", "oleaut32"],
    "cmd-batch": ["kernel32"],
    "msxml6-namespace": ["kernel32", "ole32"],
    "msxml6-writer": ["kernel32", "ole32", "oleaut32"],
    "moniker-persistence": ["kernel32", "ole32"],
    "null-device": ["kernel32"],
    "memory-reset": ["kernel32"],
    "acl-paths": ["kernel32", "advapi32"],
    "acl-inherit-preserve": ["kernel32", "advapi32"],
    "create-appcontainer-token": ["kernel32", "advapi32"],
    "rsa-decode": ["kernel32", "crypt32"],
    "crypt-key-wrap": ["kernel32", "advapi32"],
    "copyfile-sharing": ["kernel32"],
    "directory-create": ["kernel32"],
    "attribute-alias": ["kernel32"],
    "debug-breakin": ["kernel32", "ntdll"],
    "loaded-modules": ["kernel32"],
    "device-id-ex": ["kernel32"],
    "ime-description": ["kernel32", "user32"],
    "hard-error": ["kernel32"],
    "query-debug-buffer": ["kernel32", "ntdll"],
    "adapter-device-name": ["kernel32", "user32"],
    "iphlpapi-startup": ["kernel32", "ws2_32"],
    "wlan-interface": ["kernel32", "iphlpapi", "shell32"],
    "optional-network-exports": ["kernel32"],
    "u1-libraries-contract": ["kernel32", "combase", "ole32"],
    "u1-winevent-contract": ["kernel32", "user32", "ole32", "uiautomationcore"],
    "u1-audio-session": ["kernel32", "ole32", "mmdevapi"],
    "u1-process-contract": ["kernel32", "ntdll"],
    "u1-nls-contract": ["kernel32"],
    "u2-secur32-contract": ["kernel32", "secur32"],
    "u2-display-shell-contract": ["kernel32", "user32", "gdi32", "shcore", "shell32"],
    "u2-setupapi-contract": ["kernel32", "setupapi"],
    "u2-windowscodecs-contract": ["kernel32", "windowscodecs"],
    "uxtheme-darkmode-contract": ["kernel32", "user32"],
    "designmode": ["kernel32", "combase"],
    "winrt-radio": ["kernel32", "combase"],
    "ro-metadata": ["kernel32", "combase", "ole32"],
    "registry-handles": ["kernel32", "advapi32"],
    "shell32-exports": ["kernel32"],
    "shell-localized-name": ["kernel32"],
    "window-style": ["kernel32", "user32"],
    "drawtext-calc": ["kernel32", "user32", "gdi32"],
    "tooltip-font": ["kernel32", "user32", "gdi32", "comctl32"],
    "dpi-process-default": ["kernel32", "user32"],
    "setupapi-driver-ansi": ["kernel32", "setupapi"],
    "setupapi-create-device": ["kernel32", "shell32"],
    "smbios-layout": ["kernel32"],
    "msi-readonly-commit": ["kernel32", "ole32", "msi"],
    "msi-view-revision": ["kernel32", "ole32", "msi"],
    "msi-cab-overlap": ["kernel32", "ole32", "msi"],
    "orpc-class-acl": ["kernel32", "ole32", "oleaut32"],
    "odbc-sql-fallback": ["kernel32", "advapi32"],
    "msi-transform-codepage": ["kernel32", "ole32", "msi"],
    "registry-scale": ["kernel32", "advapi32"],
    "pdh-processor-time": ["kernel32", "pdh", "advapi32"],
    "msvcrt-positional-printf": ["kernel32"],
    "mdi-nonchild": ["kernel32", "user32"],
    "mdi-superclass": ["kernel32", "user32"],
    "mdi-hidden": ["kernel32", "user32"],
    "gl-front-present": ["kernel32", "user32", "gdi32"],
    "gl-proxy-texture": ["kernel32", "user32", "gdi32"],
    "gl-vertex-indirect": ["kernel32", "user32", "gdi32"],
    "gl-ubo-binding": ["kernel32", "user32", "gdi32"],
    "gl-cad-raster": ["kernel32", "user32", "gdi32"],
    "gl-wide-lines-cull": ["kernel32", "user32", "gdi32"],
    "glsl-modern-compat": ["kernel32", "user32", "gdi32"],
    "own-dc": ["kernel32", "user32", "gdi32"],
    "wgl-accum-format": ["kernel32", "user32", "gdi32"],
    "tab-hittest": ["kernel32", "user32", "comctl32"],
    "window-maximize-workarea": ["kernel32", "user32"],
    "popup-window-position": ["kernel32", "user32"],
    "window-shape-clip": ["kernel32", "user32", "gdi32"],
    "windowscodecsext-proxy": ["kernel32"],
    "ole-typeinfo-marshal": ["kernel32", "user32", "ole32", "oleaut32"],
    "typelib-wildcard-import": ["kernel32", "advapi32", "ole32", "oleaut32"],
    "ui-pane-controls": ["kernel32", "user32", "comctl32", "ole32", "oleaut32"],
    "thread-teb-reuse": ["kernel32"],
    "threadpool-timer-ex": ["kernel32", "ntdll", "ole32", "oleaut32"],
    "spi-menu-latency": ["kernel32", "user32", "gdi32", "ole32", "d3d11", "d2d1"],
    "viewport-grow-hold": ["kernel32", "user32", "gdi32", "d3d11", "win32u"],
    "gdi-cad-drawing": ["kernel32", "gdi32"],
    "printer-reset-dc": ["kernel32", "gdi32"],
    "pagesetup-custom-template": ["kernel32", "user32", "comdlg32"],
    "modal-owner-order": ["kernel32", "user32"],
    "taskdialog-timer": ["kernel32", "user32", "comctl32"],
    "dos-device-paths": ["kernel32"],
    "mf-session-topology": ["kernel32", "mfplat", "mf", "ole32"],
    "batch15-mf-codec-contract": ["kernel32", "ntdll", "mfplat", "ole32"],
    "rtl-get-version": ["kernel32", "ntdll"],
    "x86-large-va": ["kernel32"],
    "section-image-mapping": ["kernel32"],
    "section-reserve-view": ["kernel32", "ntdll"],
    "reserve-object": ["kernel32"],
    "section-bulk-write": ["kernel32"],
    "gdi-fast32-contract": ["kernel32", "gdi32"],
    "winhttp-autoproxy-cache": ["kernel32", "ws2_32", "winhttp"],
    "rbutton-contextmenu": ["kernel32", "user32"],
    "vfs-deferred-open": ["kernel32", "advapi32"],
    "oppo-ipc-and-remote": ["kernel32", "ntdll", "psapi", "imm32", "wtsapi32", "ws2_32"],
    "thread-query-length": ["kernel32", "ntdll"],
    "hidden-parent-focus": ["kernel32", "user32", "ntdll"],
    "icu-line-break-contract": ["kernel32"],
    "heap-uaf-and-dsound-unload": ["kernel32", "user32"],
}


NATIVE_CASES = {
    "batch26b-journal": ["kernel32", "ntdll", "msvcrt"],
}


ADMIN_CASES = {
    "odbc-sql-fallback",  # Temporary HKLM driver registration is part of this fixture.
    "batch26c-companions",
    "batch17-nlm-contract",
    "batch17-dns-contract",
    "batch16-service-security",
    "acl-inherit-preserve",
    "batch16-samr-contract",
    "batch16-sspi-contract",
    "batch9f-harderror-box",
}


def command(args, **kwargs):
    print("+", subprocess.list2cmdline([str(arg) for arg in args]), flush=True)
    return subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def assert_isolated_runtime(mime):
    if not mime.is_file():
        raise SystemExit("--mime must name an existing Mime executable")
    if not Path("/proc").is_dir():
        raise SystemExit("The automatic --run guard currently supports Linux only")
    for variable, default in [("XDG_DATA_HOME", Path.home() / ".local/share"),
                              ("XDG_STATE_HOME", Path.home() / ".local/state")]:
        value = os.environ.get(variable)
        if not value or Path(value).resolve() == default.resolve():
            raise SystemExit("Set an isolated " + variable + "; the daily environment is not allowed")
    p = subprocess.run(["pgrep", "-f", "^mime-vmm$"], capture_output=True, text=True)
    if p.returncode == 0:
        raise SystemExit("A Mime VM is already running. Refusing to switch, stop, or restart it.")
    if p.returncode != 1:
        raise SystemExit("Could not establish that no Mime VM is running")


def fixtures(output):
    directory = Path(tempfile.mkdtemp(prefix="rsa-fixtures-", dir=output))
    previous_mask = os.umask(0o077)
    try:
        (directory / "message.txt").write_bytes(b"Mime independent RSA compatibility regression\n")
        command(["openssl", "genrsa", "-traditional", "-out", directory / "private.pem", "2048"])
        command(["openssl", "rsa", "-in", directory / "private.pem", "-traditional", "-outform", "DER",
                 "-out", directory / "private.der"])
        command(["openssl", "rsa", "-in", directory / "private.pem", "-RSAPublicKey_out", "-outform", "DER",
                 "-out", directory / "public.der"])
        command(["openssl", "dgst", "-sha256", "-binary", "-out", directory / "hash.bin",
                 directory / "message.txt"])
        command(["openssl", "dgst", "-sha256", "-sign", directory / "private.pem", "-out",
                 directory / "expected.sig", directory / "message.txt"])
    finally:
        os.umask(previous_mask)
    return directory


def build_image_trust_fixture(output):
    source = HERE / "support" / "image-trust"
    for arch, target in [("x64", "x86_64-pc-windows-msvc"), ("arm64", "aarch64-pc-windows-msvc")]:
        with tempfile.TemporaryDirectory(prefix=f"image-trust-{arch}-", dir=output) as directory:
            directory = Path(directory)
            command([sys.executable, source / "make_vectors.py", directory / "vectors.h", "--arch", arch])
            command(["clang", "--target=" + target, "-std=c23", "-ffreestanding", "-fno-stack-protector",
                     "-DMIME_KERNEL=1", "-I", directory, "-I", ROOT / "include", "-I", ROOT / "guest/include",
                     "-I", ROOT / "guest/ntos", "-I", ROOT / "guest/rtl", "-I", ROOT / "guest/lib",
                     "-c", source / "contract.c", "-o", output / f"image-trust-{arch}.obj"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="Existing Mime CMake build directory")
    parser.add_argument("--output", type=Path, help="Test output directory; defaults to BUILD/compat-tests")
    parser.add_argument("--run", action="store_true", help="Also run PE tests in an explicitly isolated environment")
    parser.add_argument("--mime", type=Path, help="Frozen Mime executable to use with --run")
    parser.add_argument("--build-image-trust", action="store_true",
                        help="Compile the isolated kernel CI fixture for x64 and ARM64 (requires Python cryptography)")
    args = parser.parse_args()
    build = args.build.resolve()
    output = (args.output or build / "compat-tests").resolve()
    for executable in ("clang", "lld-link", "openssl"):
        if not shutil.which(executable):
            raise SystemExit("Required executable is unavailable: " + executable)
    if args.run:
        if not args.mime:
            parser.error("--run requires --mime")
        assert_isolated_runtime(args.mime.resolve())
    output.mkdir(parents=True, exist_ok=True)
    if args.build_image_trust:
        build_image_trust_fixture(output)

    # This host-only test does not start Mime or read a C: drive.
    host = output / "cfb-write"
    command(["clang", "-std=c23", "-g", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-I", ROOT / "guest/lib/compound", HERE / "cfb-write.c",
             ROOT / "guest/lib/compound/compound.c", ROOT / "guest/lib/compound/write.c", "-o", host])
    with (output / "cfb-write.log").open("w") as log:
        command([host], stdout=log, stderr=subprocess.STDOUT)
    print((output / "cfb-write.log").read_text(), end="")
    command([sys.executable, HERE / "batch14-storage-host.py", output / "batch14-host"])
    command([sys.executable, HERE / "batch15-codec-host.py", output / "batch15-host"])
    host = output / "u3-compiler-host"
    compiler_sources = sorted((ROOT / "guest/lib/hlsl").glob("*.c")) + \
        sorted((ROOT / "guest/lib/dxbc").glob("*.c")) + sorted((ROOT / "guest/lib/dxil").glob("*.c"))
    command(["clang", "-std=c23", "-g", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-I", ROOT / "guest/lib", "-I", ROOT / "third_party/SPIRV-Cross",
             HERE / "u3-compiler-host.c", *compiler_sources, "-o", host])
    with (output / "u3-compiler-host.log").open("w") as log:
        command([host], stdout=log, stderr=subprocess.STDOUT)
    print((output / "u3-compiler-host.log").read_text(), end="")
    if sys.platform.startswith("linux"):
        host = output / "daemon-output-host"
        command(["clang", "-std=gnu23", "-D_GNU_SOURCE", "-g", "-O1", "-pthread",
                 "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-I", ROOT / "guest/lib", "-I", ROOT / "include", "-I", ROOT / "gen",
                 HERE / "daemon-output-host.c", ROOT / "host/ipc.c", "-o", host])
        command([host], timeout=30)
        command([sys.executable, HERE / "u2-fallback-host.py", output / "u2-fallback-host"])
        command([sys.executable, HERE / "u3-sync-host.py", output / "u3-sync-host"])
        host = output / "batch27-host"
        command(["clang", "-std=gnu23", "-g", "-O1", "-fsanitize=undefined", "-pthread",
                 "-I", ROOT / "include", HERE / "batch27-host.c", "-o", host])
        command([host], cwd=output, timeout=15)
        command([sys.executable, HERE / "b1-host.py", output / "b1-host"])
        command([sys.executable, HERE / "b2-host.py", output / "b2-host"])
    material = fixtures(output)
    windows_directory = "Z:" + str(material).replace("/", "\\") + "\\"
    rsa_define = "-DMIME_RSA_FIXTURE_DIR=L" + json.dumps(windows_directory)

    binaries = []
    targets = [("x64", "x86_64-pc-windows-msvc"), ("x86", "i686-pc-windows-msvc")]
    native = "arm64" if (build / "lib" / "kernel32.lib").is_file() else "x64"
    if native == "arm64":
        targets.append(("arm64", "aarch64-pc-windows-msvc"))
    for arch, target in targets:
        library_directory = build / "lib" if arch == "arm64" else build / "lib" / arch
        cases = ({name: CASES[name] for name in ("section-image-mapping", "section-reserve-view")}
                 if arch == "arm64" else CASES)
        if arch == native:
            cases = {**cases, **NATIVE_CASES}
        for name, libraries in cases.items():
            obj = output / (name + "-" + arch + ".obj")
            exe = output / (name + "-" + arch + ".exe")
            compile_args = ["clang", "--target=" + target, "-std=c23", "-ffreestanding", "-fasynchronous-unwind-tables",
                            "-fno-stack-protector", "-mno-stack-arg-probe", "-O1",
                            "-I", ROOT / "include", "-I", ROOT / "guest/include", "-I", ROOT / "guest/rtl"]
            if name == "rsa-decode":
                compile_args.append(rsa_define)
            if name in ("wsi-alpha-contract", "batch28-vulkan-owner", "u3-vulkan-contract", "vk-descriptor-pool-ids"):
                compile_args += ["-I", ROOT / "third_party/khronos"]
            command(compile_args + ["-c", HERE / (name + ".c"), "-o", obj])
            objects = [obj]
            if name == "esent-p1-faults":
                for source in sorted((ROOT / "guest/esent").glob("*.c")):
                    if source.name == "snapshot.c":  # included with test-only I/O wrappers
                        continue
                    fixture_obj = output / f"esent-{source.stem}-{arch}.obj"
                    command(compile_args + ["-c", source, "-o", fixture_obj])
                    objects.append(fixture_obj)
            if name == "batch29-appuri":
                for unit in ("appuri_manifest", "appuri_policy", "appuri_registration"):
                    source = ROOT / "guest/windows_storage" / (unit + ".c")
                    fixture_obj = output / (unit + "-" + arch + ".obj")
                    command(compile_args + ["-c", source, "-o", fixture_obj])
                    objects.append(fixture_obj)
            imports = [library_directory / (library + ".lib") for library in libraries]
            if not all(path.is_file() for path in imports):
                raise SystemExit("Build Mime first; expected import libraries are missing")
            if name == "batch28-vulkan-owner":
                case_dir = output / (name + "-" + arch)
                case_dir.mkdir(exist_ok=True)
                exe = case_dir / exe.name
                shadow = case_dir / "vulkan-1.obj"
                command(compile_args + ["-c", HERE / "batch28-vulkan-shadow.c", "-o", shadow])
                command(["lld-link", "/dll", "/noentry", "/nodefaultlib", "/out:" + str(shadow.with_suffix(".dll")), shadow])
            link = ["lld-link", "/entry:mainCRTStartup", "/subsystem:console", "/nodefaultlib"]
            if name == "u1-nls-contract":
                link += ["/manifest:embed", "/manifestinput:" + str(HERE / "u1-nls-contract.manifest")]
            if name == "section-image-mapping" and arch == "x86":
                command(link + ["/largeaddressaware:no", "/out:" + str(exe), *objects, *imports])
                binaries.append(exe)
                exe = exe.with_name(name + "-laa-x86.exe")
                link.append("/largeaddressaware")
            command(link + ["/out:" + str(exe), *objects, *imports])
            if name == "quark-startup-contract":
                fixture = exe.with_suffix(".dll")
                fixture_obj = exe.with_suffix(".dll.obj")
                command(compile_args + ["-DCOMPAT_UNSIGNED_DLL", "-c", HERE / (name + ".c"), "-o", fixture_obj])
                command(["lld-link", "/dll", "/noentry", "/nodefaultlib", "/out:" + str(fixture), fixture_obj])
            if name == "exit-critical-section":
                fixture = exe.with_suffix(".dll")
                fixture_obj = exe.with_suffix(".dll.obj")
                entry = "DllMain" if arch == "x64" else "DllMain@12"
                command(compile_args + ["-DCOMPAT_CS_FIXTURE", "-c", HERE / (name + ".c"), "-o", fixture_obj])
                command(["lld-link", "/dll", "/entry:" + entry, "/nodefaultlib", "/out:" + str(fixture),
                         fixture_obj, library_directory / "kernel32.lib"])
            binaries.append(exe)
    print("Host sanitizer regression passed; built %d PE regression programs." % len(binaries))
    if not args.run:
        print("PE programs were not executed. --run is opt-in and requires an isolated environment.")
        return
    # Check again after building so a user VM opened during compilation is not disturbed.
    assert_isolated_runtime(args.mime.resolve())
    for exe in binaries:
        log_path = exe.with_suffix(".log")
        case_name = exe.stem.rsplit("-", 1)[0]
        run_cmd = [args.mime.resolve(), "run"]
        if case_name in ADMIN_CASES:
            run_cmd.append("--admin")
        run_cmd.append(exe)
        with log_path.open("w") as log:
            command(run_cmd, stdout=log, stderr=subprocess.STDOUT, timeout=120)
        text = log_path.read_text(errors="replace")
        print(text, end="")
        if "FAIL" in text or "REGRESSION PASS" not in text:
            raise SystemExit("Regression did not report success: " + exe.name)
        if case_name == "batch26c-companions" and "Batch 26C terminal output" not in text:
            raise SystemExit("NtDisplayString did not reach the launching terminal: " + exe.name)
    print("All PE regressions passed. The test VM is left running; it was not stopped or restarted.")


if __name__ == "__main__":
    main()
