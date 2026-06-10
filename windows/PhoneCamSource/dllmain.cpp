// COM entry points + self-registration for the PhoneCam virtual camera media source.

#include "VCamActivate.h"

#include <new>
#include <string>

volatile long g_objectCount = 0;
static HMODULE g_module = nullptr;

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

namespace {

class ClassFactory : public Microsoft::WRL::RuntimeClass<
                         Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                         IClassFactory> {
public:
    ClassFactory() { DllAddRefObject(); }
    ~ClassFactory() override { DllReleaseObject(); }

    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto activate = Microsoft::WRL::Make<VCamActivate>();
        if (!activate) return E_OUTOFMEMORY;
        RETURN_IF_FAILED_H(activate->Initialize());
        return activate.CopyTo(riid, object);
    }

    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) DllAddRefObject(); else DllReleaseObject();
        return S_OK;
    }
};

} // namespace

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (clsid != CLSID_PhoneCamActivate) return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = Microsoft::WRL::Make<ClassFactory>();
    if (!factory) return E_OUTOFMEMORY;
    return factory.CopyTo(riid, object);
}

STDAPI DllCanUnloadNow() {
    return g_objectCount == 0 ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(g_module, path, MAX_PATH))
        return HRESULT_FROM_WIN32(GetLastError());

    const std::wstring keyPath =
        std::wstring(L"Software\\Classes\\CLSID\\") + kPhoneCamActivateClsidString;
    const std::wstring inprocPath = keyPath + L"\\InProcServer32";

    HKEY key = nullptr;
    LONG status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath.c_str(), 0, nullptr, 0,
                                  KEY_WRITE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
    const wchar_t description[] = L"PhoneCam Virtual Camera Media Source";
    RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(description),
                   sizeof(description));
    RegCloseKey(key);

    status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, inprocPath.c_str(), 0, nullptr, 0,
                             KEY_WRITE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
    RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(path),
                   static_cast<DWORD>((wcslen(path) + 1) * sizeof(wchar_t)));
    const wchar_t threading[] = L"Both";
    RegSetValueExW(key, L"ThreadingModel", 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(threading), sizeof(threading));
    RegCloseKey(key);
    return S_OK;
}

STDAPI DllUnregisterServer() {
    const std::wstring keyPath =
        std::wstring(L"Software\\Classes\\CLSID\\") + kPhoneCamActivateClsidString;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, keyPath.c_str());
    return S_OK;
}
