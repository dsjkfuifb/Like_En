#pragma once

#include <msctf.h>

namespace bime {

// Returns true if the active TSF context (via GUID_PROP_INPUTSCOPE) or focused
// Win32 Edit control (via ES_PASSWORD) indicates a password/PIN input field.
// Safe to call inside an active TSF edit session with a valid edit cookie.
bool IsPasswordContext(ITfContext* pContext, TfEditCookie ec);

// Convenience non-locking entry point for callers outside an edit session
// (e.g. OnSetFocus, OnTestKeyDown). Checks only Win32 ES_PASSWORD /
// EM_GETPASSWORDCHAR without calling RequestEditSession.
bool IsPasswordInputScope(ITfContext* pContext, TfClientId tid = TF_CLIENTID_NULL);

}  // namespace bime
