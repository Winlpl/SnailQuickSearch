#include "xjs_memlock.h"

#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#include <ntsecapi.h>
#include <cwchar>
#include <vector>

#ifndef STATUS_OBJECT_NAME_NOT_FOUND
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#endif

namespace xjs {

/* 令牌侧：进程令牌是否持有 SeLockMemoryPrivilege（*enabled = 特权是否已启用） */
static bool TokenHasLockPrivilege(bool* enabled) {
    *enabled = false;
    LUID luid = {};
    if (!LookupPrivilegeValueW(nullptr, SE_LOCK_MEMORY_NAME, &luid)) return false;
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    bool has = false;
    DWORD n = 0;
    GetTokenInformation(tok, TokenPrivileges, nullptr, 0, &n);
    if (n) {
        std::vector<BYTE> buf(n);
        if (GetTokenInformation(tok, TokenPrivileges, buf.data(), n, &n)) {
            const auto* tp = reinterpret_cast<const TOKEN_PRIVILEGES*>(buf.data());
            for (DWORD i = 0; i < tp->PrivilegeCount; ++i) {
                if (tp->Privileges[i].Luid.HighPart == luid.HighPart &&
                    tp->Privileges[i].Luid.LowPart == luid.LowPart) {
                    has = true;
                    *enabled = (tp->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED) != 0;
                    break;
                }
            }
        }
    }
    CloseHandle(tok);
    return has;
}

int MemLockQuery() {
    bool tokOn = false;
    const bool tokHas = TokenHasLockPrivilege(&tokOn);
    int st = MemLockFailed;
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD n = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &n);
        if (n) {
            std::vector<BYTE> buf(n);
            if (GetTokenInformation(tok, TokenUser, buf.data(), n, &n)) {
                PSID sid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
                LSA_HANDLE pol = nullptr;
                LSA_OBJECT_ATTRIBUTES oa = { sizeof(oa) };
                if (LsaOpenPolicy(nullptr, &oa, POLICY_LOOKUP_NAMES, &pol) == 0) {
                    PLSA_UNICODE_STRING rights = nullptr;
                    ULONG cnt = 0;
                    NTSTATUS sr = LsaEnumerateAccountRights(pol, sid, &rights, &cnt);
                    if (sr == 0 || sr == STATUS_OBJECT_NAME_NOT_FOUND) {
                        bool polHas = false;
                        for (ULONG i = 0; rights && i < cnt; ++i) {
                            const ULONG len = rights[i].Length / sizeof(WCHAR);
                            if (len == wcslen(SE_LOCK_MEMORY_NAME) &&
                                _wcsnicmp(rights[i].Buffer, SE_LOCK_MEMORY_NAME, len) == 0) {
                                polHas = true;
                                break;
                            }
                        }
                        if (!polHas)          st = tokHas ? MemLockRemoved : MemLockNever;
                        else if (!tokHas)     st = MemLockGranted;
                        else                  st = tokOn ? MemLockEnabled : MemLockGrantedOff;
                    }
                    if (rights) LsaFreeMemory(rights);
                    LsaClose(pol);
                }
            }
        }
        CloseHandle(tok);
    }
    return st;
}

bool MemLockApply(bool enable) {
    bool ok = false;
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD n = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &n);
        if (n) {
            std::vector<BYTE> buf(n);
            if (GetTokenInformation(tok, TokenUser, buf.data(), n, &n)) {
                PSID sid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
                LSA_HANDLE pol = nullptr;
                LSA_OBJECT_ATTRIBUTES oa = { sizeof(oa) };
                if (LsaOpenPolicy(nullptr, &oa, POLICY_ALL_ACCESS, &pol) == 0) {
                    LSA_UNICODE_STRING r;
                    r.Buffer = const_cast<PWSTR>(SE_LOCK_MEMORY_NAME);
                    r.Length = static_cast<USHORT>(wcslen(SE_LOCK_MEMORY_NAME) * sizeof(WCHAR));
                    r.MaximumLength = static_cast<USHORT>(r.Length + sizeof(WCHAR));
                    NTSTATUS sr = enable ? LsaAddAccountRights(pol, sid, &r, 1)
                                         : LsaRemoveAccountRights(pol, sid, FALSE, &r, 1);
                    ok = (sr == 0);
                    LsaClose(pol);
                }
            }
        }
        CloseHandle(tok);
    }
    return ok;
}

bool MemLockSupported() { return true; }

} // namespace xjs
#endif
