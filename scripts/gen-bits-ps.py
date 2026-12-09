#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Generate Mime's dual-ABI BITS proxy tables and machine registration."""

import argparse
from dataclasses import dataclass
from pathlib import Path
import re
from uuid import UUID

ROOT = Path(__file__).resolve().parents[1]
CLSID = UUID("c39b9e24-54ad-4b3a-8e63-0d13c875aa45")


@dataclass(frozen=True)
class Param:
    name: str
    ctype: str              # Type of the native server's local variable.
    wire: str = "FIXED"
    out: bool = False
    size: str = ""
    iid: str = ""
    ref: str = ""           # Related count or length, serialized before this parameter.
    capacity: str = ""      # Request count for an enumerator result.
    by_ref: bool = False
    decl: str = ""

    def signature(self):
        t = self.decl or self.ctype + (" *" if self.by_ref else "")
        return t + ("" if t.endswith("*") else " ") + self.name

    def client(self):
        return ("(void *)" if self.by_ref or self.wire == "ITEMS" else "&") + self.name

    def server(self):
        return self.name if self.decl == "BYTE *" else "&" + self.name

    def invoke(self):
        return self.server() if self.by_ref else self.name


def arg(ctype, name, *, out=False, size=""):
    return Param(name, ctype, out=out, size=size, by_ref=out)


def str_arg(name, out=False):
    return Param(name, "LPWSTR" if out else "LPCWSTR", "STRING", out, by_ref=out)


def obj(iid, name, out=False):
    return Param(name, iid + " *", "OBJECT", out, iid=iid, by_ref=out)


def method(name, *params):
    return name, params


def get(name, ctype, param, size=""):
    return method(name, arg(ctype, param, out=True, size=size))


def set_(name, ctype, param):
    return method(name, arg(ctype, param))


def get_str(name, param):
    return method(name, str_arg(param, True))


MANAGER = [
    method("CreateJob", str_arg("name"), arg("BG_JOB_TYPE", "type"), arg("GUID", "id", out=True),
           obj("IBackgroundCopyJob", "job", True)),
    method("GetJob", Param("id", "GUID", decl="REFGUID", by_ref=True), obj("IBackgroundCopyJob", "job", True)),
    method("EnumJobs", arg("DWORD", "flags"), obj("IEnumBackgroundCopyJobs", "jobs", True)),
    method("GetErrorDescription", arg("HRESULT", "code"), arg("DWORD", "language"), str_arg("text", True)),
]
JOB = [
    method("AddFileSet", arg("ULONG", "count"), Param("files", "BG_FILE_INFO *", "FILES", ref="count")),
    method("AddFile", str_arg("remote"), str_arg("local")),
    method("EnumFiles", obj("IEnumBackgroundCopyFiles", "files", True)),
    method("Suspend"), method("Resume"), method("Cancel"), method("Complete"),
    get("GetId", "GUID", "id"), get("GetType", "BG_JOB_TYPE", "type"),
    get("GetProgress", "BG_JOB_PROGRESS", "progress"), get("GetTimes", "BG_JOB_TIMES", "times"),
    get("GetState", "BG_JOB_STATE", "state"), method("GetError", obj("IBackgroundCopyError", "error", True)),
    get_str("GetOwner", "owner"), method("SetDisplayName", str_arg("name")), get_str("GetDisplayName", "name"),
    method("SetDescription", str_arg("text")), get_str("GetDescription", "text"),
    set_("SetPriority", "BG_JOB_PRIORITY", "priority"), get("GetPriority", "BG_JOB_PRIORITY", "priority"),
    set_("SetNotifyFlags", "ULONG", "flags"), get("GetNotifyFlags", "ULONG", "flags"),
    method("SetNotifyInterface", obj("IUnknown", "notify")), method("GetNotifyInterface", obj("IUnknown", "notify", True)),
    set_("SetMinimumRetryDelay", "ULONG", "seconds"), get("GetMinimumRetryDelay", "ULONG", "seconds"),
    set_("SetNoProgressTimeout", "ULONG", "seconds"), get("GetNoProgressTimeout", "ULONG", "seconds"),
    get("GetErrorCount", "ULONG", "errors"),
    method("SetProxySettings", arg("BG_JOB_PROXY_USAGE", "usage"), str_arg("list"), str_arg("bypass")),
    method("GetProxySettings", arg("BG_JOB_PROXY_USAGE", "usage", out=True), str_arg("list", True), str_arg("bypass", True)),
    method("TakeOwnership"),
]
JOB2 = JOB + [
    method("SetNotifyCmdLine", str_arg("program"), str_arg("parameters")),
    method("GetNotifyCmdLine", str_arg("program", True), str_arg("parameters", True)),
    get("GetReplyProgress", "BG_JOB_REPLY_PROGRESS", "progress"),
    method("GetReplyData", Param("buffer", "BYTE *", "REPLY", True, ref="length", by_ref=True),
           arg("UINT64", "length", out=True)),
    method("SetReplyFileName", str_arg("name")), get_str("GetReplyFileName", "name"),
    method("SetCredentials", Param("credentials", "BG_AUTH_CREDENTIALS *", "CREDENTIALS")),
    method("RemoveCredentials", arg("BG_AUTH_TARGET", "target"), arg("BG_AUTH_SCHEME", "scheme")),
]
JOB3 = JOB2 + [
    method("ReplaceRemotePrefix", str_arg("old_prefix"), str_arg("new_prefix")),
    method("AddFileWithRanges", str_arg("remote"), str_arg("local"), arg("DWORD", "count"),
           Param("ranges", "BG_FILE_RANGE *", "RANGES", ref="count")),
    set_("SetFileACLFlags", "DWORD", "flags"), get("GetFileACLFlags", "DWORD", "flags"),
]
JOB4 = JOB3 + [
    set_("SetPeerCachingFlags", "DWORD", "flags"), get("GetPeerCachingFlags", "DWORD", "flags"),
    get("GetOwnerIntegrityLevel", "ULONG", "level"), get("GetOwnerElevationState", "BOOL", "elevated"),
    set_("SetMaximumDownloadTime", "ULONG", "seconds"), get("GetMaximumDownloadTime", "ULONG", "seconds"),
]
FILE = [
    get_str("GetRemoteName", "name"), get_str("GetLocalName", "name"),
    get("GetProgress", "BG_FILE_PROGRESS", "progress", "20"),
]
FILE2 = FILE + [
    method("GetFileRanges", arg("DWORD", "count", out=True),
           Param("ranges", "BG_FILE_RANGE *", "RANGES", True, ref="count", by_ref=True)),
    method("SetRemoteName", str_arg("name")),
]
ERROR = [
    method("GetError", arg("BG_ERROR_CONTEXT", "context", out=True), arg("HRESULT", "code", out=True)),
    method("GetFile", obj("IBackgroundCopyFile", "file", True)),
    method("GetErrorDescription", arg("DWORD", "language"), str_arg("text", True)),
    method("GetErrorContextDescription", arg("DWORD", "language"), str_arg("text", True)),
    get_str("GetProtocol", "protocol"),
]
CALLBACK = [
    method("JobTransferred", obj("IBackgroundCopyJob", "job")),
    method("JobError", obj("IBackgroundCopyJob", "job"), obj("IBackgroundCopyError", "error")),
    method("JobModification", obj("IBackgroundCopyJob", "job"), arg("DWORD", "reserved")),
]
CALLBACK2 = CALLBACK + [method("FileTransferred", obj("IBackgroundCopyJob", "job"), obj("IBackgroundCopyFile", "file"))]
CALLBACK3 = CALLBACK2 + [
    method("FileRangesTransferred", obj("IBackgroundCopyJob", "job"), obj("IBackgroundCopyFile", "file"),
           arg("DWORD", "count"), Param("ranges", "const BG_FILE_RANGE *", "RANGES", ref="count")),
]
HTTP = [
    method("SetClientCertificateByID", arg("BG_CERT_STORE_LOCATION", "location"), str_arg("store"),
           Param("hash", "BYTE", size="20", by_ref=True, decl="BYTE *")),
    method("SetClientCertificateByName", arg("BG_CERT_STORE_LOCATION", "location"), str_arg("store"), str_arg("subject")),
    method("RemoveClientCertificate"),
    method("GetClientCertificate", arg("BG_CERT_STORE_LOCATION", "location", out=True), str_arg("store", True),
           Param("hash", "BYTE *", "HASH", True, by_ref=True), str_arg("subject", True)),
    method("SetCustomHeaders", str_arg("headers")), get_str("GetCustomHeaders", "headers"),
    set_("SetSecurityFlags", "ULONG", "flags"), get("GetSecurityFlags", "ULONG", "flags"),
]
HTTP2 = HTTP + [method("SetHttpMethod", str_arg("method")), get_str("GetHttpMethod", "method")]


def enum(iface, item):
    return [
        method("Next", arg("ULONG", "count"),
               Param("items", item + " **", "ITEMS", True, iid=item, ref="fetched", capacity="count"),
               arg("ULONG", "fetched", out=True)),
        method("Skip", arg("ULONG", "count")), method("Reset"), method("Clone", obj(iface, "copy", True)),
        get("GetCount", "ULONG", "count"),
    ]


# Each row is a distinct IID even when bits_service.h shares a C vtable type.
IFACES = [
    ("IBackgroundCopyManager", "IBackgroundCopyManager", MANAGER),
    ("IBackgroundCopyJob", "IBackgroundCopyJob5", JOB),
    ("IBackgroundCopyJob2", "IBackgroundCopyJob5", JOB2),
    ("IBackgroundCopyJob3", "IBackgroundCopyJob5", JOB3),
    ("IBackgroundCopyJob4", "IBackgroundCopyJob5", JOB4),
    ("IBackgroundCopyFile", "IBackgroundCopyFile6", FILE),
    ("IBackgroundCopyFile2", "IBackgroundCopyFile6", FILE2),
    ("IBackgroundCopyError", "IBackgroundCopyError", ERROR),
    ("IEnumBackgroundCopyJobs", "IEnumBackgroundCopyJobs", enum("IEnumBackgroundCopyJobs", "IBackgroundCopyJob")),
    ("IEnumBackgroundCopyFiles", "IEnumBackgroundCopyFiles", enum("IEnumBackgroundCopyFiles", "IBackgroundCopyFile")),
    ("IBackgroundCopyCallback", "IBackgroundCopyCallback3", CALLBACK),
    ("IBackgroundCopyCallback2", "IBackgroundCopyCallback3", CALLBACK2),
    ("IBackgroundCopyCallback3", "IBackgroundCopyCallback3", CALLBACK3),
    ("IBackgroundCopyJobHttpOptions", "IBackgroundCopyJobHttpOptions3", HTTP),
    ("IBackgroundCopyJobHttpOptions2", "IBackgroundCopyJobHttpOptions3", HTTP2),
]


def guid_initializer(uuid):
    a, b, c, *rest = uuid.fields
    return f"{{0x{a:08x}, 0x{b:04x}, 0x{c:04x}, {{{', '.join(f'0x{x:02x}' for x in uuid.bytes[8:])}}}}}"


def emit_method(ctype, opnum, name, params):
    ident = ctype + "_" + name
    # Correlated counts must be serialized/decoded before arrays, even when after the array in the C prototype.
    order = sorted(params, key=lambda p: bool(p.ref))
    indices = {p.name: i for i, p in enumerate(order)}
    spec = ident + "_params" if params else "nullptr"
    args = "args" if params else "nullptr"
    lines = []
    if params:
        lines.append(f"static const PS_PARAM {spec}[] = {{")
        for p in order:
            fields = [f".kind = PS_{p.wire}"]
            if p.out:
                fields.append(".out = TRUE")
            if p.wire == "FIXED":
                size = "20" if p.decl == "BYTE *" else f"sizeof({p.ctype})"
                fields += [f".size = {p.size or size}", f".native = {size}"]
            for attr, value in (("ref", p.ref), ("capacity", p.capacity)):
                if value:
                    assert indices[value] < indices[p.name]
                    fields.append(f".{attr} = {indices[value]}")
            if p.iid:
                fields.append(f".iid = &IID_{p.iid}")
            lines.append("    {" + ", ".join(fields) + "},")
        lines += ["};", ""]
    lines.append(f"static HRESULT STDMETHODCALLTYPE proxy_{ident}({ctype} *self" +
                 "".join(", " + p.signature() for p in params) + ")")
    lines.append("{")
    if name == "Next":
        lines += ["    if (!fetched && count != 1)", "        return E_INVALIDARG;", "    ULONG actual = 0;"]
    if params:
        expr = ["&actual" if name == "Next" and p.name == "fetched" else p.client() for p in order]
        lines.append("    void *args[] = {" + ", ".join(expr) + "};")
    invoke = f"ps_call(self, {opnum}, {spec}, {len(params)}, {args})"
    if name == "Next":
        lines += [f"    HRESULT hr = {invoke};", "    if (fetched)", "        *fetched = actual;", "    return hr;"]
    else:
        lines += [f"    return {invoke};"]
    lines += ["}", f"static_assert(__builtin_types_compatible_p(__typeof__(&proxy_{ident}),",
              f"                                           __typeof__((({ctype}Vtbl *)0)->{name})), \"{name} prototype\");",
              f"static_assert(offsetof({ctype}Vtbl, {name}) == {opnum} * sizeof(void *), \"{name} slot\");", ""]

    lines += [f"static HRESULT stub_{ident}(void *object, PS_READER *reader, PS_WRITER *writer)", "{",
              f"    {ctype} *self = object;"]
    for p in params:
        if p.decl == "BYTE *":
            lines.append(f"    BYTE {p.name}[20] = {{0}};")
        else:
            lines.append(f"    {p.ctype} {p.name} = {{0}};")
    if params:
        lines.append("    void *args[] = {" + ", ".join(p.server() for p in order) + "};")
    lines += ["    HRESULT hr;", "    __try {", f"        hr = ps_request(reader, {spec}, {len(params)}, {args});",
              "        if (SUCCEEDED(hr)) {",
              f"            HRESULT result = self->lpVtbl->{name}(self" + "".join(", " + p.invoke() for p in params) + ");",
              f"            hr = ps_reply(writer, {spec}, {len(params)}, {args}, result);", "        }", "    }",
              "    __finally {", f"        ps_drop_args({spec}, {len(params)}, {args}, TRUE);", "    }",
              "    return hr;", "}", ""]
    return lines


def proxy_header():
    out = ["/* Generated by scripts/gen-bits-ps.py; do not edit. */", "",
           f"static const CLSID bits_proxy_clsid = {guid_initializer(CLSID)};", ""]
    emitted = {}
    for iface, ctype, methods in IFACES:
        for n, (name, params) in enumerate(methods, 3):
            key = (ctype, name)
            if key not in emitted:
                out += emit_method(ctype, n, name, params)
                emitted[key] = (n, params)
            else:
                assert emitted[key] == (n, params)
        out += [f"static const struct {{ const IID *iid; const void *methods[{len(methods) + 3}]; }} proxy_{iface} = {{",
                f"    &IID_{iface}, {{", "        IUnknown_QueryInterface_Proxy, IUnknown_AddRef_Proxy, IUnknown_Release_Proxy,"]
        out += [f"        proxy_{ctype}_{name}," for name, _ in methods]
        out += ["    },", "};", f"static const PS_METHOD methods_{iface}[] = {{", "    nullptr, nullptr, nullptr,"]
        out += [f"    stub_{ctype}_{name}," for name, _ in methods]
        out += ["};", f"static const CInterfaceStubVtbl stub_{iface} = {{",
                f"    {{&IID_{iface}, nullptr, ARRAYSIZE(methods_{iface}), nullptr}},",
                "    {.Invoke = ps_invoke},", "};", ""]
    for vtbl, type_ in (("proxy", "CInterfaceProxyVtbl"), ("stub", "CInterfaceStubVtbl")):
        out += [f"static const {type_} *const bits_{vtbl}_tables[] = {{"]
        out += [f"    (const {type_} *)&{vtbl}_{iface}," for iface, _, _ in IFACES]
        out += ["    nullptr,", "};", ""]
    out += ["static const PS_METHOD *const bits_methods[] = {"]
    out += [f"    methods_{iface}," for iface, _, _ in IFACES]
    out += ["};", "", "static int WINAPI bits_lookup(const IID *iid, int *index)", "{",
            "    for (int i = 0; i < (int)ARRAYSIZE(bits_methods); ++i) {",
            "        if (IsEqualIID(iid, bits_stub_tables[i]->header.piid)) {", "            *index = i;",
            "            return 1;", "        }", "    }", "    return 0;", "}", "",
            "static const ProxyFileInfo bits_file = {",
            "    .pProxyVtblList = (const PCInterfaceProxyVtblList *)bits_proxy_tables,",
            "    .pStubVtblList = (const PCInterfaceStubVtblList *)bits_stub_tables,",
            "    .pIIDLookupRtn = bits_lookup,", "    .TableSize = ARRAYSIZE(bits_methods),", "    .TableVersion = 1,", "};",
            "static const ProxyFileInfo *bits_files[] = {&bits_file, nullptr};", ""]
    return "\n".join(out)


def registrations():
    source = (ROOT / "guest/include/mime/win32/bits_service.h").read_text()
    iids = {}
    for name, args in re.findall(r"MIME_DEFINE_GUID\(IID_(\w+),\s*([^)]*)\)", source):
        first, second, third, *rest = (int(s.strip(), 16) for s in args.split(","))
        raw = first.to_bytes(4, "big") + second.to_bytes(2, "big") + third.to_bytes(2, "big") + bytes(rest)
        iids[name] = str(UUID(bytes=raw)).upper()
    cls = "{" + str(CLSID).upper() + "}"
    out = ["; Generated by scripts/gen-bits-ps.py; regc mirrors CLSID and Interface into the WOW64 view.",
           fr"[HKCR\CLSID\{cls}]", '@="Mime BITS Proxy/Stub"', "", fr"[HKCR\CLSID\{cls}\InprocServer32]",
           r'@=expand:"%SystemRoot%\\System32\\mimebitsps.dll"', '"ThreadingModel"="Both"', ""]
    for iface, _, _ in IFACES:
        key = fr"HKCR\Interface\{{{iids[iface]}}}"
        out += [f"[{key}]", f'@="{iface}"', "", fr"[{key}\ProxyStubClsid32]", f'@="{cls}"', ""]
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="check generated files without touching them")
    check = parser.parse_args().check
    for path, text in ((ROOT / "gen/mimebitsps/ps.h", proxy_header()),
                       (ROOT / "data/registry/bits-proxy.reg", registrations())):
        if check:
            if not path.exists() or path.read_text() != text:
                parser.error(f"generated file is stale: {path}")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)


if __name__ == "__main__":
    main()
