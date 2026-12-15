/* U2 windowscodecs accepts a non-Microsoft vendor GUID for its built-in codecs. */
#include <mime/win32/winbase.h>
#include <mime/win32/wincodec.h>

typedef HRESULT(WINAPI *CREATE_FACTORY_FN)(UINT, IWICImagingFactory **);

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    HMODULE wc = LoadLibraryW(L"windowscodecs.dll");
    CREATE_FACTORY_FN create_factory = wc ? (void *)GetProcAddress(wc, "WICCreateImagingFactory_Proxy") : nullptr;
    check(wc && create_factory, "WIC factory proxy resolves");
    IWICImagingFactory *factory = nullptr;
    HRESULT hr = create_factory ? create_factory(WINCODEC_SDK_VERSION2, &factory) : E_FAIL;
    check(SUCCEEDED(hr) && factory, "create WIC factory");
    static const GUID vendor = {0x12345678, 0x9abc, 0xdef0, {1, 2, 3, 4, 5, 6, 7, 8}};
    if (factory) {
        IWICBitmapDecoder *decoder = nullptr;
        hr = factory->lpVtbl->CreateDecoder(factory, &GUID_ContainerFormatPng, &vendor, &decoder);
        check(SUCCEEDED(hr) && decoder, "PNG decoder creation ignores a foreign vendor GUID");
        if (decoder)
            decoder->lpVtbl->Release(decoder);
        IWICBitmapEncoder *encoder = nullptr;
        hr = factory->lpVtbl->CreateEncoder(factory, &GUID_ContainerFormatPng, &vendor, &encoder);
        check(SUCCEEDED(hr) && encoder, "PNG encoder creation ignores a foreign vendor GUID");
        if (encoder)
            encoder->lpVtbl->Release(encoder);
        factory->lpVtbl->Release(factory);
    }
    if (wc)
        FreeLibrary(wc);
    check(!failures, "U2 WINDOWSCODECS REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
