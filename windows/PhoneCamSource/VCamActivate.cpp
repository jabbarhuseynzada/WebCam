#include "VCamActivate.h"

using Microsoft::WRL::Make;

IFACEMETHODIMP VCamActivate::ActivateObject(REFIID riid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;

    auto source = Make<VCamSource>();
    if (!source) return E_OUTOFMEMORY;
    RETURN_IF_FAILED_H(source->Initialize(attributes_.Get()));
    source_ = source;
    return source_.CopyTo(riid, object);
}

IFACEMETHODIMP VCamActivate::ShutdownObject() {
    return S_OK;
}

IFACEMETHODIMP VCamActivate::DetachObject() {
    source_.Reset();
    return S_OK;
}
