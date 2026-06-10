#pragma once
// Common includes and the activator CLSID for the PhoneCam virtual camera media source.

// Include order matters: initguid.h must come after ole2.h and before the KS/MF
// headers so the KS property-set GUIDs get defined exactly once in this DLL.
#include <unknwn.h>
#include <windows.h>
#include <ole2.h>
#include <initguid.h>
#include <ks.h>
#include <ksproxy.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mferror.h>
#include <wrl/implements.h>
#include <wrl/module.h>

// {A3F5B8E2-6C41-4D9A-9E2F-1D8C0B7A5F3E}
DEFINE_GUID(CLSID_PhoneCamActivate,
            0xa3f5b8e2, 0x6c41, 0x4d9a, 0x9e, 0x2f, 0x1d, 0x8c, 0x0b, 0x7a, 0x5f, 0x3e);

constexpr wchar_t kPhoneCamActivateClsidString[] = L"{A3F5B8E2-6C41-4D9A-9E2F-1D8C0B7A5F3E}";
constexpr wchar_t kPhoneCamFriendlyName[] = L"PhoneCam";

#define RETURN_IF_FAILED_H(expr)                  \
    do {                                          \
        const HRESULT hr_ = (expr);               \
        if (FAILED(hr_)) return hr_;              \
    } while (0)

// DLL-wide live-object counter for DllCanUnloadNow.
extern volatile long g_objectCount;
inline void DllAddRefObject() { InterlockedIncrement(&g_objectCount); }
inline void DllReleaseObject() { InterlockedDecrement(&g_objectCount); }
