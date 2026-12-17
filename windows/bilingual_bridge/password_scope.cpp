#include "password_scope.hpp"

#include <windows.h>
#include <inputscope.h>

namespace bime {

namespace {

// GUID_PROP_INPUTSCOPE from Windows SDK <inputscope.h>
const GUID kGuidPropInputScope = {
    0x1713dd5a, 0x68e7, 0x4a5b,
    {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}
};

bool IsSensitiveInputScope(InputScope scope) {
    return scope == IS_PASSWORD ||
           scope == IS_NUMERIC_PIN ||
           scope == IS_ALPHANUMERIC_PIN;
}

bool IsFocusedHwndPasswordStyle() {
    HWND hwnd = ::GetFocus();
    if (!hwnd) {
        GUITHREADINFO gti{};
        gti.cbSize = sizeof(gti);
        if (::GetGUIThreadInfo(::GetCurrentThreadId(), &gti)) {
            hwnd = gti.hwndFocus;
        }
    }
    if (!hwnd || !::IsWindow(hwnd)) {
        return false;
    }

    WCHAR class_name[64] = {};
    const int len = ::GetClassNameW(hwnd, class_name, 64);
    if (len <= 0) {
        return false;
    }

    // Only interpret ES_PASSWORD (0x0020) on standard Edit / RichEdit controls to
    // avoid colliding with unrelated control-specific style bits (e.g. Button/Static).
    const bool is_edit_ctrl =
        ::_wcsicmp(class_name, L"Edit") == 0 ||
        ::wcsstr(class_name, L"RichEdit") != nullptr ||
        ::wcsstr(class_name, L"RICHEDIT") != nullptr;
    if (!is_edit_ctrl) {
        return false;
    }

    const LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & ES_PASSWORD) != 0) {
        return true;
    }

    const LRESULT pwd_char = ::SendMessageW(hwnd, EM_GETPASSWORDCHAR, 0, 0);
    return pwd_char != 0;
}

}  // namespace

bool IsPasswordContext(ITfContext* pContext, TfEditCookie ec) {
    if (IsFocusedHwndPasswordStyle()) {
        return true;
    }
    if (!pContext || ec == TF_INVALID_EDIT_COOKIE) {
        return false;
    }

    ITfReadOnlyProperty* pProp = nullptr;
    HRESULT hr = pContext->GetAppProperty(kGuidPropInputScope, &pProp);
    if (FAILED(hr) || !pProp) {
        return false;
    }

    ITfRange* pRange = nullptr;
    TF_SELECTION sel{};
    ULONG fetched = 0;
    hr = pContext->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched);
    if (SUCCEEDED(hr) && fetched > 0 && sel.range) {
        pRange = sel.range;  // takes ownership
    } else {
        (void)pContext->GetStart(ec, &pRange);
    }

    bool is_password = false;
    if (pRange) {
        VARIANT var;
        ::VariantInit(&var);
        hr = pProp->GetValue(ec, pRange, &var);
        if (SUCCEEDED(hr) && var.vt == VT_UNKNOWN && var.punkVal != nullptr) {
            ITfInputScope* pInputScope = nullptr;
            hr = var.punkVal->QueryInterface(__uuidof(ITfInputScope),
                                             reinterpret_cast<void**>(&pInputScope));
            if (SUCCEEDED(hr) && pInputScope) {
                InputScope* pScopes = nullptr;
                UINT count = 0;
                hr = pInputScope->GetInputScopes(&pScopes, &count);
                if (SUCCEEDED(hr) && pScopes) {
                    for (UINT i = 0; i < count; ++i) {
                        if (IsSensitiveInputScope(pScopes[i])) {
                            is_password = true;
                            break;
                        }
                    }
                    ::CoTaskMemFree(pScopes);
                }
                pInputScope->Release();
            }
        }
        ::VariantClear(&var);
        pRange->Release();
    }

    pProp->Release();
    return is_password;
}

bool IsPasswordInputScope(ITfContext* pContext, TfClientId tid) {
    (void)pContext;
    (void)tid;
    // Never call RequestEditSession(TF_ES_SYNC) from OnTestKeyDown/OnKeyDown/
    // OnSetFocus; full TSF InputScope inspection runs inside DoEditSession(ec).
    return IsFocusedHwndPasswordStyle();
}

}  // namespace bime
