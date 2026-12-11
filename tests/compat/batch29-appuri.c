/* Local server activation, immutable URI views and their fixed-width wire ABI.
 * The manifest and policy cases use the same parser objects as discovery. */
#include "../../guest/windows_storage/appuri.h"
#include <mime/ntapi.h>
#include <mime/win32/shldisp.h>
#include <mime/win32/shellapi.h>

DECLSPEC_IMPORT IStream *WINAPI SHCreateMemStream(const BYTE *data, UINT size);

static unsigned failures;
static void check(BOOL passed, const char *what)
{
    DWORD wrote;
    HANDLE log=GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(log,passed?"PASS ":"FAIL ",5,&wrote,nullptr);
    WriteFile(log,what,lstrlenA(what),&wrote,nullptr);
    WriteFile(log,"\r\n",2,&wrote,nullptr);
    failures+=!passed;
}

static const char xml[] =
    "<Package xmlns='http://schemas.microsoft.com/appx/manifest/foundation/windows10'"
    " xmlns:handler='http://schemas.microsoft.com/appx/manifest/uap/windows10/3' xmlns:other='urn:other'>"
    "<Identity Name='Fixture.App' Publisher='CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US'"
    " Version='1.0.0.0' ProcessorArchitecture='neutral'/>"
    "<Applications><Application Id='Links' Executable='bin\\links.exe' EntryPoint='Windows.FullTrustApplication'>"
    "<Extensions><handler:Extension Category='windows.appUriHandler'><handler:AppUriHandler>"
    "<other:Host Name='spoof.example'/><handler:Host Name='site.example'/><handler:Host Name='site.example'/>"
    "</handler:AppUriHandler></handler:Extension></Extensions></Application>"
    "<Application Id='Other'><Extensions><handler:Extension Category='windows.protocol'>"
    "<handler:AppUriHandler><handler:Host Name='site.example'/></handler:AppUriHandler>"
    "</handler:Extension></Extensions></Application></Applications></Package>";

static void declarations(PCWSTR host, PCWSTR full, UINT32 expected, HRESULT status)
{
    URI_HANDLER package={};
    wcscpy(package.full,full);
    URI_ADDRESS address={};
    wcscpy(address.host,host);
    IStream *stream=SHCreateMemStream((const BYTE *)xml,sizeof(xml)-1);
    URI_HANDLERS handlers={};
    HRESULT hr=stream ? UriReadManifest(stream,&address,&package,&handlers) : E_OUTOFMEMORY;
    check(hr==status && handlers.count==expected,"manifest namespace, extension, identity and deduplication");
    if (handlers.count) check(!wcscmp(handlers.items[0].app,L"Links") && handlers.items[0].desktop,"declaring application identity");
    if (stream) stream->lpVtbl->Release(stream);
    UriClear(&handlers);
}

static void policy(PCWSTR path,PCWSTR family,HRESULT expected)
{
    static const WCHAR source[]=L"[{\"packageFamilyName\":\"Fixture.App_8wekyb3d8bbwe\","
        L"\"paths\":[\"/docs/*\"],\"excludePaths\":[\"/docs/private/*\"]}]";
    URI_ADDRESS address={.path=path,.path_length=(UINT32)wcslen(path)};
    HSTRING text=nullptr;
    HRESULT hr=WindowsCreateString(source,RTL_NUMBER_OF(source)-1,&text);
    if (SUCCEEDED(hr)) hr=UriAuthorizePolicy(&address,family,text,FALSE);
    check(hr==expected,"website grant binds the package family and path with exclusion precedence");
    WindowsDeleteString(text);
}

typedef struct { HSTRING host, progid; } PAIR;
typedef HRESULT (STDMETHODCALLTYPE *QUERY)(IUnknown *,HSTRING,HSTRING,IUnknown **);
typedef HRESULT (STDMETHODCALLTYPE *VIEW_SIZE)(IUnknown *,UINT32 *);
typedef HRESULT (STDMETHODCALLTYPE *AT)(IUnknown *,UINT32,PAIR *);
typedef HRESULT (STDMETHODCALLTYPE *INDEX)(IUnknown *,PAIR,UINT32 *,BOOLEAN *);
typedef HRESULT (STDMETHODCALLTYPE *MANY)(IUnknown *,UINT32,UINT32,PAIR *,UINT32 *);
#define SLOT(t,o,i) ((t)((*(void ***)(o))[i]))

static IClassFactory *get_factory(BOOL wow64)
{
    DWORD context = CLSCTX_LOCAL_SERVER |
        (wow64 ? CLSCTX_ACTIVATE_32_BIT_SERVER : CLSCTX_ACTIVATE_64_BIT_SERVER);
    IClassFactory *factory = nullptr;
    HRESULT hr = CoGetClassObject(&CLSID_AppUriBroker, context, nullptr, &IID_IClassFactory, (void **)&factory);
    char message[128];
    _snprintf(message, sizeof(message), "CoGetClassObject for %u-bit broker returned 0x%08lx",
              wow64 ? 32u : 64u, (ULONG)hr);
    check(hr == S_OK && factory, message);
    if (hr != S_OK && factory) {
        factory->lpVtbl->Release(factory);
        factory = nullptr;
    }
    return factory;
}

static void check_factory_process(IClassFactory *factory, BOOL wow64)
{
    /* Mime's standard OBJREF stores the exporter PID in the high half of the OXID. */
    struct {
        DWORD signature, flags;
        IID iid;
        ULONG std_flags, public_refs;
        ULONGLONG oxid;
    } ref;
    IStream *stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (SUCCEEDED(hr))
        hr = CoMarshalInterface(stream, &IID_IClassFactory, (IUnknown *)factory, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL);
    BOOL marshaled = SUCCEEDED(hr);
    ULONG read = 0;
    LARGE_INTEGER zero = {};
    if (marshaled)
        hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
    if (SUCCEEDED(hr))
        hr = stream->lpVtbl->Read(stream, &ref, sizeof(ref), &read);
    DWORD pid = 0;
    if (hr == S_OK && read == sizeof(ref) && ref.signature == 0x574f454d && ref.flags == 1 &&
        IsEqualIID(&ref.iid, &IID_IClassFactory))
        pid = (DWORD)(ref.oxid >> 32);
    if (marshaled && SUCCEEDED(stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr)))
        CoReleaseMarshalData(stream);
    if (stream)
        stream->lpVtbl->Release(stream);

    HANDLE process = pid && pid != GetCurrentProcessId() ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    USHORT machine = 0, native = 0;
    BOOL queried = process && IsWow64Process2(process, &machine, &native);
    if (process)
        CloseHandle(process);
    if (!machine)
        machine = native;
    char message[128];
    _snprintf(message, sizeof(message), "factory server PID %lu, machine 0x%04x, expected %u-bit",
              pid, (unsigned)machine, wow64 ? 32u : 64u);
    check(queried && (wow64 ? machine == IMAGE_FILE_MACHINE_I386
                            : machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64), message);
}

static void remote(void)
{
    BOOL caller32 = sizeof(void *) == 4;
    /* The x64 fixture leaves a 32-bit host running. Ensure it is also present for a standalone x86 run. */
    if (caller32) {
        IClassFactory *same_width = get_factory(TRUE);
        if (same_width) {
            check_factory_process(same_width, TRUE);
            same_width->lpVtbl->Release(same_width);
        }
    }
    IClassFactory *factory = get_factory(!caller32);
    if (!factory)
        return;
    check_factory_process(factory, !caller32);

    IServiceProvider *broker = nullptr;
    HRESULT hr = factory->lpVtbl->CreateInstance(factory, nullptr, &IID_AppUriBroker, (void **)&broker);
    factory->lpVtbl->Release(factory);
    char message[128];
    _snprintf(message, sizeof(message), "IClassFactory::CreateInstance for broker returned 0x%08lx", (ULONG)hr);
    check(hr == S_OK && broker, message);
    if (hr != S_OK || !broker) {
        if (broker)
            broker->lpVtbl->Release(broker);
        return;
    }
    IMimeUriActivation *activation = nullptr;
    hr = broker->lpVtbl->QueryInterface(broker, &IID_MimeUriActivation, (void **)&activation);
    check(hr == E_NOINTERFACE && !activation, "marshaled broker carries no activation interface");
    if (activation) activation->lpVtbl->Release(activation);
    IUnknown *query=nullptr, *view=nullptr;
    hr=broker->lpVtbl->QueryService(broker,&SID_AppUriQuery,&IID_AppUriQuery,(void **)&query);
    broker->lpVtbl->Release(broker);
    check(hr==S_OK && query,"marshal provider and resolve query service");
    if (!query) return;
    HSTRING url=nullptr,user=nullptr;
    static const WCHAR address[]=L"https://appuri-regression.invalid/path";
    WindowsCreateString(address,RTL_NUMBER_OF(address)-1,&url);
    WindowsCreateString(L"S-1-0-0",7,&user);
    hr=SLOT(QUERY,query,14)(query,url,user,&view);
    check(hr==E_ACCESSDENIED && !view,"foreign caller SID is denied");
    hr=SLOT(QUERY,query,14)(query,url,nullptr,&view);
    check(hr==S_OK && view,"unregistered domain produces a successful query");
    if (view) {
        UINT32 n=99;
        check(SLOT(VIEW_SIZE,view,7)(view,&n)==S_OK && !n,"empty snapshot size");
        view->lpVtbl->Release(view);
    }
    WindowsDeleteString(user);
    WindowsDeleteString(url);
    query->lpVtbl->Release(query);
}

static void wire(void)
{
    /* OBJREF_CUSTOM and one nonempty by-value pair, identical on both widths. */
    struct {
        DWORD signature,flags;
        IID iid;
        CLSID decoder;
        DWORD extension,bytes,version,kind,count,host_length;
        WCHAR host[4];
        DWORD progid_length;
        WCHAR progid[4];
    } image={0x574f454d,4,IID_AppUriView,CLSID_MimeUriMarshal,0,36,1,3,1,4,L"site",4,L"Prog"};
    IStream *s=SHCreateMemStream((BYTE *)&image,sizeof(image));
    IUnknown *view=nullptr;
    HRESULT hr=s ? CoUnmarshalInterface(s,&IID_AppUriView,(void **)&view) : E_OUTOFMEMORY;
    check(hr==S_OK && view,"decode a nonempty architecture-neutral snapshot");
    if (view) {
        PAIR p={};
        UINT32 n=0,index=99;
        BOOLEAN found=FALSE;
        check(SLOT(VIEW_SIZE,view,7)(view,&n)==S_OK && n==1,"nonempty snapshot size");
        hr=SLOT(AT,view,6)(view,0,&p);
        check(hr==S_OK && !wcscmp(WindowsGetStringRawBuffer(p.host,nullptr),L"site") &&
              !wcscmp(WindowsGetStringRawBuffer(p.progid,nullptr),L"Prog"),"GetAt returns owned strings");
        check(SLOT(INDEX,view,8)(view,p,&index,&found)==S_OK && found && index==0,"IndexOf compares both strings");
        WindowsDeleteString(p.host);
        WindowsDeleteString(p.progid);
        check(SLOT(MANY,view,9)(view,0,1,&p,&n)==S_OK && n==1,"GetMany copies complete records");
        WindowsDeleteString(p.host);
        WindowsDeleteString(p.progid);
        check(SLOT(AT,view,6)(view,1,&p)==E_BOUNDS && !p.host && !p.progid,"out-of-range index");
        IStream *serialized=nullptr;
        hr=CreateStreamOnHGlobal(nullptr,TRUE,&serialized);
        if (SUCCEEDED(hr)) hr=CoMarshalInterface(serialized,&IID_AppUriView,view,MSHCTX_LOCAL,nullptr,MSHLFLAGS_NORMAL);
        view->lpVtbl->Release(view);
        if (SUCCEEDED(hr)) {
            LARGE_INTEGER zero={};
            hr=serialized->lpVtbl->Seek(serialized,zero,STREAM_SEEK_SET,nullptr);
            BYTE data[sizeof(image)];
            ULONG read=0;
            if (SUCCEEDED(hr)) hr=serialized->lpVtbl->Read(serialized,data,sizeof(data),&read);
            check(hr==S_OK && read==sizeof(image) && !memcmp(data,&image,sizeof(data)),"wire encoding agrees across widths");
        } else check(FALSE,"marshal nonempty snapshot");
        if (serialized) serialized->lpVtbl->Release(serialized);
    }
    if (s) s->lpVtbl->Release(s);
    image.host_length=0xffffffffu;
    s=SHCreateMemStream((BYTE *)&image,sizeof(image));
    if (s) {
        view=nullptr;
        check(FAILED(CoUnmarshalInterface(s,&IID_AppUriView,(void **)&view)) && !view,"oversized wire length rejected");
        s->lpVtbl->Release(s);
    }
}

static void activation_results(void)
{
    static const WCHAR address[] = L"https://appuri-regression.invalid/path";
    static const WCHAR stale[] = MIME_APP_URI_PROGID_PREFIX
        L"0000000000000000000000000000000000000000000000000000000000000000";
    HMODULE module;
    IMimeUriActivation *broker;
    HRESULT hr = MimeOpenUriActivation(&module, &broker);
    check(hr == S_OK, "open the installed URI activation broker");
    if (hr != S_OK)
        return;
    check(broker->lpVtbl->Activate(broker, address, nullptr) == MIME_APP_URI_USE_BROWSER,
          "no handler explicitly selects the browser");
    HANDLE process = (HANDLE)(ULONG_PTR)1;
    hr = broker->lpVtbl->ActivateWithProcess(broker, address, stale, &process);
    check(hr == HRESULT_FROM_WIN32(1237) && !process, "stale selection cannot launch or fall back");
    broker->lpVtbl->Release(broker);
    FreeLibrary(module);

    SHELLEXECUTEINFOW info = {.cbSize = sizeof(info), .lpFile = address, .lpClass = stale,
                            .fMask = SEE_MASK_CLASSNAME | SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI};
    check(!ShellExecuteExW(&info) && GetLastError() == 1237 && !info.hProcess,
          "explicit shell activation returns the stale-selection error");
}

static void selection_generation(void)
{
    HANDLE token;
    NTSTATUS status = NtOpenProcessToken(NtCurrentProcess(), 8 /* TOKEN_QUERY */, &token);
    check(NT_SUCCESS(status), "query the fixture token");
    if (!NT_SUCCESS(status))
        return;
    URI_HANDLER handler = {.full = L"Fixture.App_1.0.0.0_neutral__8wekyb3d8bbwe", .app = L"Links",
                           .root = L"C:\\Fixture", .executable = L"Links.exe", .authority = L"site.example",
                           .desktop = TRUE};
    static const WCHAR address[] = L"https://site.example/path", sid[] = L"S-1-5-21-1";
    WCHAR original[RTL_NUMBER_OF(handler.progid)];
    HRESULT hr = UriSelectionName(&handler, address, sid, token);
    check(hr == S_OK, "compute the selection ProgID");
    if (hr == S_OK) {
        wcscpy(original, handler.progid);
        handler.manifest.ftLastAccessTime.dwLowDateTime++;
        check(UriSelectionName(&handler, address, sid, token) == S_OK && !wcscmp(original, handler.progid),
              "reading the manifest preserves its selection");
        check(UriSelectionName(&handler, L"https://site.example/other", sid, token) == S_OK &&
              wcscmp(original, handler.progid), "selection binds the URL");
        check(UriSelectionName(&handler, address, L"S-1-5-21-2", token) == S_OK &&
              wcscmp(original, handler.progid), "selection binds the caller SID");
        handler.enrollment.dwLowDateTime++;
        check(UriSelectionName(&handler, address, sid, token) == S_OK &&
              wcscmp(original, handler.progid), "same package version changes selection after re-enrollment");
        handler.enrollment.dwLowDateTime--;
        wcscpy(handler.full, L"Fixture.App_2.0.0.0_neutral__8wekyb3d8bbwe");
        check(UriSelectionName(&handler, address, sid, token) == S_OK &&
              wcscmp(original, handler.progid), "updated package version changes the selection");
    }
    NtClose(token);
}

void mainCRTStartup(void)
{
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) ExitProcess(1);
    static const WCHAR full[]=L"Fixture.App_1.0.0.0_neutral__8wekyb3d8bbwe", family[]=L"Fixture.App_8wekyb3d8bbwe";
    declarations(L"site.example",full,1,S_OK);
    declarations(L"spoof.example",full,0,S_OK);
    declarations(L"site.example",L"Fixture.App_1.0.0.0_neutral__1111111111111",0,S_FALSE);
    policy(L"/docs/one",family,S_OK);
    policy(L"/docs/private/one",family,S_FALSE);
    policy(L"/elsewhere",family,S_FALSE);
    policy(L"/docs/one",L"Other.App_8wekyb3d8bbwe",S_FALSE);
    remote();
    wire();
    activation_results();
    selection_generation();
    check(!failures,"BATCH29 APP URI REGRESSION PASS");
    RoUninitialize();
    ExitProcess(failures!=0);
}
