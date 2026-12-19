/*
 * ev_pipe.cpp — 协议 1.5 的命名管道 IPC3 服务端 (B 路线)
 *
 * 为什么必须有这一条: v3 SDK 的客户端 (新版 工具栏客户端、升级后的 第三方文件管理器、官方 es.exe)
 * **不会**退化去连 1.4 风格的窗口消息服务端。只做窗口消息的话, 这些程序在我们这里连不上,
 * 直接判定「该协议 没运行」。官方原话: "Version 3 is for 协议 1.5 … Previous
 * versions are compatible with 协议 1.5" —— 旧客户端能连 1.5, 新客户端不连旧服务端。
 *
 * 线程模型:
 *   · 接收线程: 常驻 4 个管道实例 (官方的做法是同时架几个服务端、一连上就立刻补一个)。
 *     不预补就会留一段"谁都不在听"的窗口, 而官方客户端那一次 CreateFile 拿到
 *     ERROR_FILE_NOT_FOUND 就直接放弃并回退到不带 session 的名字 → 表现为偶发连不上。
 *   · 连接线程: 只做阻塞 I/O 与协议编解码, 不碰引擎。搜索请求投进 ev_service.cpp 那条
 *     唯一工作线程 (同一个私有结果对象必须串行), 等回包字节再写回管道。
 *   · 停止: 置 stopping + 唤醒接收线程 + 对每条在跑的句柄 CancelIoEx, 然后 join。
 *
 * 权限: 本程序默认提权 (High), 第三方文件管理器多半是 Medium。命名管道默认继承创建者的
 *   完整性标签, Medium 客户端写不进来, 所以要显式挂一个 Low 的强制标签 + Everyone 的 DACL。
 *   写 SACL 需要 SeSecurityPrivilege, 建管道那一小段临时启用、建完立刻还原。
 *
 * 输入全部来自别的进程 = 每个长度/偏移都按缓冲区实际字节数校验, 读不够就回 400, 不越界读。
 *   协议常量、帧格式、VLQ 的写法见 ev_ipc3.h 顶部。
 */
#include "ev_common.h"
#include "ev_internal.h"

#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <atomic>
#include <memory>
#include <new>
#include <stdexcept>
#include <system_error>
#include <sddl.h>

#pragma comment(lib, "kernel32.lib")
#include <aclapi.h>
#pragma comment(lib, "advapi32.lib")

namespace {

/* ==================== 进程级状态 ==================== */

volatile LONG g_stopping = 0;      /* 1 = 正在停, 所有阻塞 I/O 要立刻脱身 */
volatile LONG g_running  = 0;
std::thread   g_accept;
HANDLE        g_wakeEv   = NULL;   /* 只唤醒接收线程重判闸门 */
HANDLE        g_stopEv   = NULL;   /* 停止后保持置位, 直到全部连接线程退出 */

struct Conn;
void 取消全部连接();

std::mutex          g_mx;
std::vector<Conn*>  g_连接表;           /* g_mx 护住连接与取消事件的生存期 */
std::wstring        g_lastError;        /* 最近一次管道侧错误 (g_mx 护) */
std::wstring        g_pipeName;         /* 实际建出来的管道名 (状态与诊断都读它) */
volatile long       g_connLive = 0;     /* 当前活跃连接数 */

volatile LONG g_statConn   = 0;    /* 成功建立过的连接数 */
volatile LONG g_statSearch = 0;    /* 走管道完成的搜索数 */
volatile LONG g_statCmd    = 0;    /* 处理过的非搜索命令数 */
volatile LONG g_statReject = 0;    /* 明确拒绝 (501 / 404 / 400 / 500) 的次数 */

static const int    EV3_SLOTS       = 4;              /* 常驻监听实例数 */
static const long   EV3_MAX_CONN    = 16;             /* 并发连接上限 */
static const DWORD  EV3_IO_CHUNK    = 65536;          /* 单次 ReadFile/WriteFile 字节数 */
static const size_t EV3_MAX_PAYLOAD = 1024 * 1024;    /* 一帧请求最多信这么多字节 */

void NotePipeError(const std::wstring& w) {
    { std::lock_guard<std::mutex> lk(g_mx); g_lastError = w; }
    ev::Log(2, EvUtf16ToUtf8(w));
}

bool Stopping() { return InterlockedCompareExchange(&g_stopping, 0, 0) != 0; }

volatile LONG g_gated = 0;    /* 1 = 闸门关着 (服务被禁用 / 「启用命名管道服务」被关掉), 实例全部收掉 */

/* 每一轮现判: 三个条件任何一个不成立就收掉全部管道实例。
   用 ServiceAllowed() 而不是 ServiceOn() —— 宿主禁用后重新启用既不卸载 DLL 也不重跑 Init,
   只有再探一次启用闸, 管道才能自己回来。 */
bool GateOpen() {
    const bool ok = !Stopping() && ev::ServiceAllowed() && ev::Config().pipeEnabled;
    InterlockedExchange(&g_gated, ok ? 0 : 1);
    if (!ok) 取消全部连接();
    return ok;
}

/* ==================== 管道名 ====================
   照官方 everything_sdk3 的 _everything3_get_pipe_name 抄, 别自己推:
     \\.\PIPE\Everything IPC Session <session-id>             默认实例
     \\.\PIPE\Everything IPC Session <id> (<instance-name>)   具名实例
     \\.\PIPE\Everything IPC                                  取不到 session id 时的老形状
   官方客户端先试带 session 的名字, ERROR_FILE_NOT_FOUND 才退回不带 session 的名字;
   ES 连上后还会用 GetNamedPipeServerSessionId 校验双方会话号, 不一致直接断开。
   实例名恒空 (不做具名实例)。

   **两个名字都要架。** 本机拿真 1.5.0.1423b 实测 (--list-pipes): 它的命名空间里只有
   `Everything IPC`, 没有带 Session 的那条 —— 带 Session 的名字是 1424b 之后才换的写法
   (官方 ES 源码 ipc3.c 的注释写明了这一条)。我们只架带 Session 的名字时, 任何按 1423b
   的习惯直接开老名字的连接 (脚本、旧版工具) 都会拿到 FILE_NOT_FOUND, 而对同一台机器上的
   真 1.5a 是成功的 —— 这就是"看起来兼容, 换个客户端就断"。所以这里同时提供:
     · 带 Session 的名字 (新客户端第一选择, 且天然挡住跨会话连接)
     · 不带 Session 的老名字 (老客户端唯一的入口)
   两个名字各自常驻 EV3_SLOTS 个实例。 */
std::wstring PipeName() {
    DWORD session = 0;
    std::wstring name = L"\\\\.\\PIPE\\Everything IPC";
    if (ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        wchar_t buf[64];
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L" Session %lu", (unsigned long)session);
        name += buf;
    }
    return name;
}

/* 不带 Session 的老名字 (1423b 及更早的服务端只架这一条) */
std::wstring PipeNameLegacy() {
    return L"\\\\.\\PIPE\\Everything IPC";
}

/* ==================== 建管道实例 (带 Low 完整性标签) ==================== */

/* 只在持有 SeSecurityPrivilege 时临时启用, 出作用域立刻还原 —— 提权进程本来带着这个特权,
   但默认是关的, 不启用就写不进 SACL (CreateNamedPipe 会回 ERROR_ACCESS_DENIED)。 */
class TempSecurityPrivilege {
public:
    TempSecurityPrivilege() {
        HANDLE tok = NULL;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &tok)) return;
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (!LookupPrivilegeValueW(NULL, SE_SECURITY_NAME, &tp.Privileges[0].Luid)) { CloseHandle(tok); return; }
        if (AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL) &&
            GetLastError() == ERROR_SUCCESS) {
            m_tok = tok;
            m_on  = true;
            return;
        }
        CloseHandle(tok);
    }
    ~TempSecurityPrivilege() {
        if (!m_on) return;
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = 0;
        LookupPrivilegeValueW(NULL, SE_SECURITY_NAME, &tp.Privileges[0].Luid);
        AdjustTokenPrivileges(m_tok, FALSE, &tp, sizeof(tp), NULL, NULL);
        CloseHandle(m_tok);
    }
    TempSecurityPrivilege(const TempSecurityPrivilege&) = delete;
    TempSecurityPrivilege& operator=(const TempSecurityPrivilege&) = delete;
private:
    HANDLE m_tok = NULL;
    bool   m_on  = false;
};

HANDLE CreateInstance(SECURITY_ATTRIBUTES* sa, const std::wstring& name) {
    return CreateNamedPipeW(name.c_str(),
                            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES,
                            EV3_IO_CHUNK, EV3_IO_CHUNK, 0, sa);
}

/* ==================== 单条连接 ==================== */

struct Conn {
    HANDLE     h  = INVALID_HANDLE_VALUE;
    HANDLE     ev = NULL;                 /* manual reset, 每次 I/O 前重置 */
    HANDLE     取消事件 = NULL;           /* 永不复位, 覆盖取消后才发起 I/O 的竞态 */
    OVERLAPPED ov = {};
    /* 结果列表变更的基线: 引擎没有"结果集变了"的通知, 只能拿条目数 + 引擎状态当代理令牌 */
    bool              haveToken = false;
    long long         token     = 0;
    std::shared_ptr<EvPipeSearch> last;   /* 上一次搜索的状态, 供 GET_RESULTS / SORT 复用视口 */
};

void 取消全部连接() {
    std::lock_guard<std::mutex> lk(g_mx);
    for (Conn* c : g_连接表) {
        SetEvent(c->取消事件);
        CancelIoEx(c->h, NULL);
    }
}

bool 连接已取消(const Conn* c) {
    return Stopping() || WaitForSingleObject(c->取消事件, 0) == WAIT_OBJECT_0 ||
           WaitForSingleObject(g_stopEv, 0) == WAIT_OBJECT_0;
}

/* 一次 overlapped I/O 到底: 部分读写都要循环补, 直到 n 个字节走完。
   返回假 = 出错 / 被停止 / 对端断开。 */
bool PipeIo(Conn* c, bool writeSide, void* p, DWORD n) {
    BYTE* d = (BYTE*)p;
    for (;;) {
        if (连接已取消(c)) return false;
        if (n == 0) return true;
        const DWORD run = (n > EV3_IO_CHUNK) ? EV3_IO_CHUNK : n;
        ResetEvent(c->ev);
        c->ov = {};
        c->ov.hEvent = c->ev;
        DWORD got = 0;
        const BOOL imm = writeSide ? WriteFile(c->h, d, run, &got, &c->ov)
                                   : ReadFile(c->h, d, run, &got, &c->ov);
        if (!imm) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            HANDLE wh[3] = { c->ev, c->取消事件, g_stopEv };
            const DWORD 等待结果 = WaitForMultipleObjects(3, wh, FALSE, INFINITE);
            if (等待结果 != WAIT_OBJECT_0 || 连接已取消(c)) {
                CancelIoEx(c->h, &c->ov);
                GetOverlappedResult(c->h, &c->ov, &got, TRUE);
                return false;
            }
            if (!GetOverlappedResult(c->h, &c->ov, &got, TRUE)) return false;
        }
        if (连接已取消(c)) return false;
        if (got == 0) return false;            /* EOF: 对端已断开 */
        if (got > run) return false;           /* 不该发生, 但别让游标越界 */
        d += got;
        n -= got;
    }
}

bool PipeRead(Conn* c, void* p, DWORD n) { return PipeIo(c, false, p, n); }
bool PipeWrite(Conn* c, const void* p, DWORD n) { return PipeIo(c, true, (void*)p, n); }

void ConnRegister(Conn* c) {
    std::lock_guard<std::mutex> lk(g_mx);
    g_连接表.push_back(c);
    if (Stopping() || InterlockedCompareExchange(&g_gated, 0, 0) != 0) {
        SetEvent(c->取消事件);
        CancelIoEx(c->h, NULL);
    }
}
void ConnUnregister(Conn* c) {
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto it = g_连接表.begin(); it != g_连接表.end(); ++it) {
        if (*it == c) { g_连接表.erase(it); break; }
    }
}

/* ==================== 编码 ==================== */

constexpr size_t 帧头字节数 = sizeof(DWORD) * 2;

void 检查响应预算(size_t 已写, size_t 新增) {
    const size_t 载荷上限 = EV_MAX_REPLY_BYTES - 帧头字节数;
    if (已写 > 载荷上限 || 新增 > 载荷上限 - 已写)
        throw std::length_error("IPC3 reply exceeds byte budget");
}

void PutRaw(std::vector<BYTE>& b, const void* p, size_t n) {
    检查响应预算(b.size(), n);
    if (!n) return;
    const BYTE* q = (const BYTE*)p;
    b.insert(b.end(), q, q + n);
}
void PutDword(std::vector<BYTE>& b, DWORD v) { PutRaw(b, &v, 4); }
void PutWord(std::vector<BYTE>& b, WORD v)   { PutRaw(b, &v, 2); }
void PutByte(std::vector<BYTE>& b, BYTE v)   { PutRaw(b, &v, 1); }
void PutU64  (std::vector<BYTE>& b, unsigned long long v) { PutRaw(b, &v, 8); }
void PutSizeT(std::vector<BYTE>& b, unsigned long long v, bool is64) {
    if (is64) PutU64(b, v); else PutDword(b, (DWORD)v);
}

/* VLQ: 官方 len_vlq, **不是** protobuf varint。0xFF / 0xFFFF / 0xFFFFFFFF 是进位标记。
   写成 u32 的话服务端会静默忽略查询: 响应结构照样完整可解析、total 报 0,
   看着像"没有匹配"而不是"请求格式错" —— 这条协议的第一个坑。 */
void PutVlq(std::vector<BYTE>& b, unsigned long long v) {
    if (v < 0xFFULL) { PutByte(b, (BYTE)v); return; }
    PutByte(b, 0xFF);
    v -= 0xFFULL;
    if (v < 0xFFFFULL) { PutWord(b, (WORD)v); return; }
    PutWord(b, 0xFFFF);
    v -= 0xFFFFULL;
    if (v < 0xFFFFFFFFULL) { PutDword(b, (DWORD)v); return; }
    PutDword(b, 0xFFFFFFFF);
    v -= 0xFFFFFFFFULL;
    PutU64(b, v);
}

void PutUtf8(std::vector<BYTE>& b, const std::string& s) {
    PutVlq(b, (unsigned long long)s.size());
    if (!s.empty()) PutRaw(b, s.data(), s.size());
}
/* 长度前缀后面**不带**结尾 NUL (与 LIST2 那套相反), 多写一个字节 = 后面全挪一位 */
void PutText(std::vector<BYTE>& b, const std::wstring& w) { PutUtf8(b, EvUtf16ToUtf8(w)); }

bool ReplyFrame(Conn* c, DWORD status, const std::vector<BYTE>& payload) {
    检查响应预算(0, payload.size());
    const DWORD 帧头[2] = { status, (DWORD)payload.size() };
    return PipeWrite(c, 帧头, sizeof(帧头)) &&
           PipeWrite(c, payload.data(), (DWORD)payload.size());
}

/* 工作线程 → 管道线程的交接: 整帧编好放进槽里, 唤醒等着的那条连接。 */
void ReplyToSlot(std::shared_ptr<EvPipeSearch> ps, DWORD status, const std::vector<BYTE>& payload) {
    std::lock_guard<std::mutex> lk(ps->reply.mx);
    if (ps->reply.abandoned) return;          /* 管道线程已经走了, 别再攒内存 */
    检查响应预算(0, payload.size());
    const DWORD 帧头[2] = { status, (DWORD)payload.size() };
    ps->reply.bytes.resize(帧头字节数 + payload.size());
    memcpy(ps->reply.bytes.data(), 帧头, 帧头字节数);
    if (!payload.empty())
        memcpy(ps->reply.bytes.data() + 帧头字节数, payload.data(), payload.size());
    ps->reply.ready = true;
    if (ps->reply.ev) SetEvent(ps->reply.ev);
}

/* ==================== 解码 (客户端来的请求) ==================== */

struct Reader {
    const BYTE* p;
    size_t      n;
    size_t      i = 0;
    bool        bad = false;

    Reader(const void* buf, size_t size) : p((const BYTE*)buf), n(size) {}

    bool Need(size_t k) { if (bad || i + k > n) { bad = true; return false; } return true; }
    BYTE Byte() { if (!Need(1)) return 0; return p[i++]; }
    WORD Word()  { if (!Need(2)) return 0; WORD v; memcpy(&v, p + i, 2); i += 2; return v; }
    DWORD Dword(){ if (!Need(4)) return 0; DWORD v; memcpy(&v, p + i, 4); i += 4; return v; }
    unsigned long long U64() { if (!Need(8)) return 0; unsigned long long v; memcpy(&v, p + i, 8); i += 8; return v; }
    unsigned long long SizeT(bool is64) { return is64 ? U64() : Dword(); }
    unsigned long long Vlq() {
        const BYTE b = Byte();
        if (b != 0xFF) return b;
        if (bad) return 0;
        const WORD w = Word();
        if (w != 0xFFFF) return 0xFFULL + w;
        if (bad) return 0;
        const DWORD d = Dword();
        if (d != 0xFFFFFFFF) return 0xFFULL + 0xFFFFULL + d;
        if (bad) return 0;
        return 0xFFULL + 0xFFFFULL + 0xFFFFFFFFULL + U64();
    }
    bool Bytes(size_t k, std::string* out) {
        if (!Need(k)) return false;
        out->assign((const char*)p + i, k);
        i += k;
        return true;
    }
    /* 剩余全部字节 (文件名这类"帧长就是长度"的载荷) */
    bool Rest(std::string* out) {
        if (bad) return false;
        out->assign((const char*)p + i, n - i);
        i = n;
        return true;
    }
};

void OkDword(std::vector<BYTE>& out, DWORD v) { out.clear(); PutDword(out, v); }

/* ==================== 属性取值 ==================== */

xjs_engine* Eng() { return ev::Engine(); }

bool ItemIsDir(int fileId)  { return Eng() && xjs_db_IsDir(Eng(), fileId) != FALSE; }
bool ItemIsRoot(int fileId) { return Eng() && xjs_db_GetDriveRootId(Eng(), fileId) == fileId; }

std::wstring NameOf(int fileId)     { return Eng() ? EvUtf8ToUtf16(xjs_db_GetName(Eng(), fileId)) : L""; }
std::wstring FullPathOf(int fileId) { return Eng() ? EvUtf8ToUtf16(xjs_db_GetPath(Eng(), fileId)) : L""; }
std::wstring ParentOf(int fileId)   { return Eng() ? EvTrimSep(EvUtf8ToUtf16(xjs_db_GetParentDirectory(Eng(), fileId))) : L""; }
std::wstring RootNameOf(int fileId) {
    if (!Eng()) return L"";
    const int root = xjs_db_GetDriveRootId(Eng(), fileId);
    if (root < 0) return L"";
    return EvUtf8ToUtf16(xjs_db_GetName(Eng(), root));
}
/* 主文件名: 目录不切扩展名 (点属于名字), 与引擎 FNameNoExt 同口径 */
std::wstring StemOf(int fileId) {
    const std::wstring n = NameOf(fileId);
    if (ItemIsDir(fileId)) return n;
    const size_t dot = n.find_last_of(L'.');
    return (dot == std::wstring::npos || dot == 0) ? n : n.substr(0, dot);
}
std::wstring ParentNameOf(int fileId) {
    const std::wstring pp = ParentOf(fileId);
    if (pp.empty()) return L"";                 /* 盘符根的父路径是空串 */
    const size_t s = pp.find_last_of(L"\\/");
    return (s == std::wstring::npos) ? pp : pp.substr(s + 1);
}

unsigned long long FileTimeOf(int fileId, int which) {
    if (!Eng()) return 0;
    long long ms = 0;
    if      (which == 0) ms = xjs_db_GetModifyTime(Eng(), fileId);
    else if (which == 1) ms = xjs_db_GetCreateTime(Eng(), fileId);
    else                 ms = xjs_db_GetAccessTime(Eng(), fileId);
    return ev::ToFileTime(ms);
}

std::wstring FileTimeText(unsigned long long ft) {
    if (!ft) return L"";
    FILETIME wft;
    wft.dwLowDateTime  = (DWORD)(ft & 0xFFFFFFFFULL);
    wft.dwHighDateTime = (DWORD)(ft >> 32);
    SYSTEMTIME st, loc;
    if (!FileTimeToSystemTime(&wft, &st)) return L"";
    if (SystemTimeToTzSpecificLocalTime(NULL, &st, &loc)) st = loc;
    wchar_t b[40];
    _snwprintf_s(b, _countof(b), _TRUNCATE, L"%04d-%02d-%02d %02d:%02d:%02d",
                 (int)st.wYear, (int)st.wMonth, (int)st.wDay,
                 (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
    return b;
}

unsigned long long PropU64(DWORD id, int fileId) {
    if (!Eng()) return 0;
    switch (id) {
        case EV3_PROP_SIZE:          return (unsigned long long)xjs_db_GetFileSize(Eng(), fileId);
        case EV3_PROP_DATE_MODIFIED: return FileTimeOf(fileId, 0);
        case EV3_PROP_DATE_CREATED:  return FileTimeOf(fileId, 1);
        case EV3_PROP_DATE_ACCESSED: return FileTimeOf(fileId, 2);
        /* 运行/最近变更时间取插件那本账 (与窗口路线同一个 RunEntry, 别一边回值一边回 0)。
           账本记的是"最近一次次数改动"的时刻, 不是操作系统的"上次运行时刻"—— 这点在
           说明.md 限制 6 里已经写明, 两条路线给的是同一个值。 */
        case EV3_PROP_DATE_RUN:
        case EV3_PROP_DATE_RECENTLY_CHANGED:
            return ev::RunHistoryOn() ? ev::ToFileTime((long long)ev::RunLastMs(FullPathOf(fileId))) : 0ULL;
        default: return 0ULL;
    }
}

unsigned long long PropSizeT(DWORD id, int fileId) {
    if (!Eng()) return 0;
    switch (id) {
        case EV3_PROP_NAME_LENGTH:           return NameOf(fileId).size();
        case EV3_PROP_FULL_PATH_LENGTH:      return FullPathOf(fileId).size();
        case EV3_PROP_NAME_UTF8_LENGTH:      return (unsigned long long)EvUtf16ToUtf8(NameOf(fileId)).size();
        case EV3_PROP_FULL_PATH_UTF8_LENGTH: return (unsigned long long)EvUtf16ToUtf8(FullPathOf(fileId)).size();
        case EV3_PROP_CHILD_FILE_COUNT:      return (unsigned long long)xjs_db_GetChildrenCount(Eng(), fileId, 3);
        case EV3_PROP_CHILD_FOLDER_COUNT:    return (unsigned long long)xjs_db_GetChildrenCount(Eng(), fileId, 4);
        case EV3_PROP_CHILD_COUNT:           return (unsigned long long)(xjs_db_GetChildrenCount(Eng(), fileId, 3)
                                                                       + xjs_db_GetChildrenCount(Eng(), fileId, 4));
        case EV3_PROP_DESCENDANT_FILE_COUNT: return (unsigned long long)xjs_db_GetChildrenCount(Eng(), fileId, 0);
        case EV3_PROP_DESCENDANT_FOLDER_COUNT: return (unsigned long long)xjs_db_GetChildrenCount(Eng(), fileId, 1);
        case EV3_PROP_DESCENDANT_COUNT:      return (unsigned long long)xjs_db_GetChildrenCount(Eng(), fileId, 2);
        case EV3_PROP_FOLDER_DEPTH: {
            const int root = xjs_db_GetDriveRootId(Eng(), fileId);
            return (root >= 0) ? (unsigned long long)xjs_db_GetPathDepth(Eng(), root, fileId) : 0ULL;
        }
        default: return 0ULL;
    }
}

DWORD PropDword(DWORD id, int fileId) {
    if (!Eng()) return 0;
    if (id == EV3_PROP_ATTRIBUTES)
        return EvAttrsOf((DWORD)xjs_db_GetFileAttributes(Eng(), fileId), ItemIsDir(fileId));
    if (id == EV3_PROP_RUN_COUNT)  return ev::RunHistoryOn() ? ev::RunGet(FullPathOf(fileId)) : 0;
    return 0;
}

std::wstring PropText(DWORD id, int fileId) {
    xjs_engine* e = Eng();
    switch (id) {
        case EV3_PROP_NAME:        return NameOf(fileId);
        case EV3_PROP_PATH:
        case EV3_PROP_PARENT_PATH: return ParentOf(fileId);
        case EV3_PROP_FULL_PATH:   return FullPathOf(fileId);
        case EV3_PROP_EXTENSION:   return e ? EvUtf8ToUtf16(xjs_db_GetFileExt(e, fileId)) : L"";
        case EV3_PROP_TYPE:        return e ? EvUtf8ToUtf16(xjs_db_GetFileTypeStr(e, fileId)) : L"";
        case EV3_PROP_STEM:        return StemOf(fileId);
        case EV3_PROP_PARENT_NAME: return ParentNameOf(fileId);
        case EV3_PROP_ROOT_NAME:   return RootNameOf(fileId);
        case EV3_PROP_FILE_LIST_NAME: return L"";      /* 引擎没有 .efu 来源 */
        default: return L"";
    }
}

/* 一个属性 → 一段响应字节。
   FORMAT / HIGHLIGHT 两位在协议里意味着"这一列以文本回", 所以走文本分支。
   文本化口径: 大小 = 引擎自己的文件大小格式化 (与界面一致, 真 1.5 也回带单位的文本),
   日期 = 本地 'YYYY-MM-DD HH:MM:SS', 其余数值 = 十进制原值。
   高亮只在名称类列上打标, 与窗口路线的 HIGHLIGHTED_* 用同一个函数、同一套词。 */
void EncodeProp(std::vector<BYTE>& b, const EvPipeProp& pr, int fileId,
               const std::vector<std::wstring>& terms, bool is64) {
    const EvPipePropDef* d = EvPipePropDefOf(pr.id);
    if (!d) return;                       /* 调用方按"认不出就整条 404"挡掉了, 这里进不来 */
    const bool fmt  = (pr.flags & EV3_PROP_REQ_FORMAT) != 0;
    const bool hi   = (pr.flags & EV3_PROP_REQ_HIGHLIGHT) != 0;
    const bool date = (d->field == 2 || d->field == 3 || d->field == 4 ||
                       pr.id == EV3_PROP_DATE_RUN || pr.id == EV3_PROP_DATE_RECENTLY_CHANGED);

    if (fmt || hi) {
        if (hi) {
            switch (pr.id) {
                case EV3_PROP_NAME:      PutText(b, ev::Highlight(NameOf(fileId), terms)); return;
                case EV3_PROP_PATH:
                case EV3_PROP_PARENT_PATH: PutText(b, ev::Highlight(ParentOf(fileId), terms)); return;
                case EV3_PROP_FULL_PATH: PutText(b, ev::Highlight(FullPathOf(fileId), terms)); return;
                case EV3_PROP_STEM:      PutText(b, ev::Highlight(StemOf(fileId), terms)); return;
                case EV3_PROP_PARENT_NAME: PutText(b, ev::Highlight(ParentNameOf(fileId), terms)); return;
                default: break;           /* 其余列没有可高亮的字面段, 落到普通文本 */
            }
        }
        if (date) { PutText(b, FileTimeText(PropU64(pr.id, fileId))); return; }
        switch (d->valueType) {
            case EV3_VTYPE_UINT64: {
                const unsigned long long v = PropU64(pr.id, fileId);
                /* 客户端点了 FORMAT = 它要"能直接上屏的那串字"。真 1.5 对 Size 回的是
                   "3,622 KB" 这种带单位的文本 (本机实测), 回裸字节数等于把格式化推给对方做。
                   这里用引擎自己的文件大小格式化, 与本程序界面上的写法一致。 */
                if (pr.id == EV3_PROP_SIZE) {
                    const char* f = xjs_util_FormatFileSize((long long)v);
                    PutUtf8(b, f ? f : "");
                    return;
                }
                char t[32]; snprintf(t, sizeof(t), "%llu", v);
                PutUtf8(b, t); return;
            }
            case EV3_VTYPE_DWORD: {
                char t[32]; snprintf(t, sizeof(t), "%lu", (unsigned long)PropDword(pr.id, fileId));
                PutUtf8(b, t); return;
            }
            case EV3_VTYPE_SIZE_T: {
                char t[32]; snprintf(t, sizeof(t), "%llu", PropSizeT(pr.id, fileId));
                PutUtf8(b, t); return;
            }
            default: break;               /* 文本列走下面 */
        }
    }

    switch (d->valueType) {
        case EV3_VTYPE_PSTRING:
        case EV3_VTYPE_PSTRING_MULTISTRING:
        case EV3_VTYPE_PSTRING_STRING_REFERENCE:
        case EV3_VTYPE_PSTRING_FOLDER_REFERENCE:
        case EV3_VTYPE_PSTRING_FILE_OR_FOLDER_REF:
            PutText(b, PropText(pr.id, fileId));
            return;
        case EV3_VTYPE_UINT64: PutU64  (b, PropU64(pr.id, fileId));  return;
        case EV3_VTYPE_DWORD:  PutDword(b, PropDword(pr.id, fileId)); return;
        case EV3_VTYPE_SIZE_T: PutSizeT(b, PropSizeT(pr.id, fileId), is64); return;
        default:
            /* 表里只有上面这几类值类型; 真走到这里 = 表写错了。补一个字节让结构不塌,
               但要把错误喊出来, 不能静默错位。 */
            NotePipeError(L"IPC3 属性值类型没实现: id=" + std::to_wstring((unsigned long long)pr.id));
            PutByte(b, 0);
            return;
    }
}

/* ==================== 搜索 (cmd 7 / 22 / 23) ==================== */

bool ParseSearchPayload(DWORD cmd, Reader& r, EvRequest* req, std::string* why) {
    auto hs = std::make_shared<EvPipeSearch>();
    hs->flags = r.Dword();
    hs->cmd   = cmd;
    const bool is64 = (hs->flags & EV3_SEARCH_64BIT) != 0;

    const unsigned long long qlen = r.Vlq();
    if (r.bad || qlen > EV3_MAX_PAYLOAD) { *why = "搜索串长度越界"; return false; }
    std::string qutf8;
    if (!r.Bytes((size_t)qlen, &qutf8)) { *why = "搜索串超出请求边界"; return false; }

    hs->viewportOffset = r.SizeT(is64);
    hs->viewportCount  = r.SizeT(is64);

    const unsigned long long sortCount = r.Vlq();
    if (r.bad || sortCount > 64) { *why = "排序项数量越界"; return false; }
    for (unsigned long long i = 0; i < sortCount && !r.bad; ++i) {
        EvPipeSort s;
        s.id = r.Dword();
        s.ascending = (r.Dword() & EV3_SORT_DESCENDING) == 0;
        hs->sorts.push_back(s);
    }
    const unsigned long long propCount = r.Vlq();
    if (r.bad || propCount > 4096) { *why = "属性请求数量越界"; return false; }
    for (unsigned long long i = 0; i < propCount && !r.bad; ++i) {
        EvPipeProp p;
        p.id = r.Dword();
        p.flags = r.Dword();
        hs->props.push_back(p);
    }
    if (r.bad) { *why = "请求在边界内读不完"; return false; }
    /* 请求里不该有剩字节: 官方编码就是这两张数组收尾, 有剩说明形状不对 */
    if (r.i != r.n) { *why = "请求尾部有多余字节"; return false; }

    /* 认不出的属性号 = 整条拒绝, 不回"悄悄少了这一列"的包: 客户端按回包里的属性表逐列算
       item 偏移, 少一列就是整条结果错位 —— 与 LIST2 漏 request_flags 位是同一种事故。 */
    for (const EvPipeProp& p : hs->props) {
        if (!EvPipePropDefOf(p.id)) {
            *why = "不支持的属性号 " + std::to_string((unsigned long long)p.id);
            return false;
        }
    }
    for (const EvPipeSort& s : hs->sorts) {
        if (!EvPipePropDefOf(s.id)) {
            *why = "不支持的排序属性 " + std::to_string((unsigned long long)s.id);
            return false;
        }
    }

    req->text         = EvUtf8ToUtf16(qutf8.c_str(), (int)qutf8.size());
    req->version      = 2;                 /* 不参与打包, 只是让通用分支别误判成 v1 */
    req->wide         = true;
    req->commandLine  = false;
    req->flags        = hs->flags;         /* 低 9 位与 EVERYTHING_IPC_MATCH* 逐位同值 */
    req->requestFlags = 0;
    req->sortType     = 0;
    req->replyHwnd    = NULL;
    req->replyId      = 0;
    /* 视口两个数都是 64 位: 命中总数本来就是 int, 越界的一律夹上界而不是回错数 */
    req->offset = (DWORD)(hs->viewportOffset > 0x7FFFFFFFULL ? 0x7FFFFFFFULL : hs->viewportOffset);
    if (hs->viewportCount == 0xFFFFFFFFFFFFFFFFULL) req->maxResults = EVERYTHING_IPC_ALLRESULTS;
    else if (hs->viewportCount > 0x7FFFFFFFULL)     req->maxResults = 0x7FFFFFFF;
    else                                            req->maxResults = (DWORD)hs->viewportCount;
    req->pipe = hs;
    return true;
}

/* 工作线程上调: 跑引擎 → 编完整响应帧 → 交给等着的管道线程。 */
void ServeSearchOnWorker(const EvRequest& req, const EvConfig& cfg) {
    if (!cfg.enabled || !cfg.pipeEnabled || Stopping()) {
        ReplyToSlot(req.pipe, EV3_RESP_ERROR_NOT_FOUND, {});
        return;
    }
    {
        std::lock_guard<std::mutex> lk(req.pipe->reply.mx);
        if (req.pipe->reply.abandoned) return;
    }
    ev::CoreResult core;
    std::string diagText;
    ev::QueryCore(req, cfg, &core, &diagText);

    const EvPipeSearch& ps = *req.pipe;
    const bool is64 = (ps.flags & EV3_SEARCH_64BIT) != 0;
    std::vector<BYTE> pl;

    /* 客户端一列都没点时补三份默认列 (Name / Path / Filename)。
       官方 SDK 的 README 示例就是 SetSearchTextW + Search 之后直接 GetResultFullPathNameW,
       不显式 AddSearchPropertyRequest —— 真 1.5 服务端会自己带上默认列, 我们照做,
       否则那条最经典的用法在我们这里读出来是空串。取其中一份即可, 不多给: 每多一列,
       大结果集的回包就大一截。 */
    std::vector<EvPipeProp> effProps = ps.props;
    if (effProps.empty()) {
        effProps.push_back({ EV3_PROP_NAME,     0 });
        effProps.push_back({ EV3_PROP_PATH,     0 });
        effProps.push_back({ EV3_PROP_FULL_PATH, 0 });
    }

    /* valid_flags 里把 TOTAL_SIZE 清掉 = 明确告诉客户端"总大小我没算", 它那边留在
       UINT64_MAX 当未知。引擎没有现成的整结果集字节数出口, 要算就得多扫一遍全表 ——
       宁可给"未知", 不给一个看着像真的的 0。 */
    /* 文件夹优先档位一律清掉并显式声明 SORT_MIX: 引擎排序数组只有一个键, 做不了
       "目录优先 + 列"两键, 目录与文件混在一起按排好的序给, 不能让客户端以为我们分组排过。 */
    const DWORD valid = (ps.flags & ~(EV3_SEARCH_TOTAL_SIZE | EV3_SEARCH_FOLDERS_FIRST_MASK)) |
                        EV3_SEARCH_SORT_MIX;

    if (!core.ok) {
        /* 读不懂 / 引擎忙 / 超时: 该协议的语义是"这批没有结果", 不是"请求错了"。
           回一个结构完整、计数为 0 的结果列表, 原因留在诊断里 (与普通语法同口径)。 */
        diagText += "状态(IPC3): 查询未产出结果, 回空结果列表\n";
        PutDword(pl, valid);
        PutSizeT(pl, 0, is64);
        PutSizeT(pl, 0, is64);
        PutSizeT(pl, req.offset, is64);
        PutSizeT(pl, 0, is64);
        PutVlq(pl, 0);
    } else if (core.dirCount < 0) {
        /* 连"这批里几个目录"都拿不到 = 引擎的分类统计出口坏了。给 0 是谎报, 把总数全算成
           文件也是谎报 —— 按内部不变量破坏处理: 响亮地回服务端错误。 */
        diagText += "状态(IPC3): 分类统计没给出目录数, 拒绝回一个假装正确的计数\n";
        ev::NoteError(L"IPC3: 分类统计缺少「文件夹」项, 本次搜索回 500");
        InterlockedIncrement(&g_statReject);
        ev::DiagDump(diagText);
        ReplyToSlot(req.pipe, EV3_RESP_ERROR_OUT_OF_MEMORY, {});
        return;
    } else {
        const int total = core.total;
        int dirs = core.dirCount;
        if (dirs > total) dirs = total;
        InterlockedIncrement(&g_statSearch);
        PutDword(pl, valid);
        PutSizeT(pl, (unsigned long long)dirs, is64);
        PutSizeT(pl, (unsigned long long)(total - dirs), is64);
        /* viewport_count 回的是**这一帧真的编了多少条**: 客户端按它分配 item 数组并逐条读,
           报大了就会读到越界内存。 */
        PutSizeT(pl, req.offset, is64);
        PutSizeT(pl, (unsigned long long)core.ids.size(), is64);

        /* 排序数组回实际排成的那一键 (RunEngineCore 算的); 没排成则回空 = 引擎返回序 */
        PutVlq(pl, core.pipeSorts.size());
        for (const EvPipeSort& s : core.pipeSorts) {
            PutDword(pl, s.id);
            PutDword(pl, s.ascending ? 0u : (unsigned)EV3_SORT_DESCENDING);
        }
    }

    /* 属性表 (含值类型) 两种情况都要给: 客户端靠它算 item 里每列的偏移 */
    PutVlq(pl, effProps.size());
    for (const EvPipeProp& pr : effProps) {
        const EvPipePropDef* d = EvPipePropDefOf(pr.id);
        PutDword(pl, pr.id);
        PutDword(pl, pr.flags);
        /* 带 FORMAT / HIGHLIGHT 的列**必须**声明成文本类型: 官方客户端的文本取值器
           按 (属性号, highlight, format) 找到这一列后, 只看回包声明的值类型决定怎么读 ——
           给它 UINT64 就直接回 INVALID_PROPERTY_VALUE_TYPE, 格式化列整列变空。 */
        const bool asText = (pr.flags & (EV3_PROP_REQ_FORMAT | EV3_PROP_REQ_HIGHLIGHT)) != 0;
        PutByte(pl, (BYTE)(asText ? EV3_VTYPE_PSTRING : (d ? d->valueType : EV3_VTYPE_NULL)));
    }
    if (core.ok && core.dirCount >= 0) {
        const double tPack = EvPerfNow();
        for (int fileId : core.ids) {
            BYTE itemFlags = 0;
            if (ItemIsDir(fileId))  itemFlags |= EV3_ITEM_FOLDER;
            if (ItemIsRoot(fileId)) itemFlags |= EV3_ITEM_ROOT;
            PutByte(pl, itemFlags);
            for (const EvPipeProp& pr : effProps)
                EncodeProp(pl, pr, fileId, core.sql.terms, is64);
        }
        diagText += "打包=" + EvMs(EvPerfNow() - tPack) + " ms (" +
                    std::to_string((long long)core.ids.size()) + " 条 x " +
                    std::to_string((long long)effProps.size()) + " 列)\n";
        diagText += "状态(IPC3): 命中 " + std::to_string((long long)core.total) +
                    " (目录 " + std::to_string((long long)core.dirCount) + ") / 本帧 " +
                    std::to_string((long long)core.ids.size()) + " 条 / 负载 " +
                    std::to_string((long long)pl.size()) + " 字节\n";
    }

    ev::DiagDump(diagText);
    ReplyToSlot(req.pipe, EV3_RESP_OK, pl);
}

/* ==================== 非搜索命令 ==================== */

/* 属性号 → 显示提示 (右对齐 / 默认降序 / 默认列宽): 纯显示建议, 不影响数据。 */
DWORD PropRightAligned(DWORD id) {
    const EvPipePropDef* d = EvPipePropDefOf(id);
    if (!d) return 0;
    return (d->valueType == EV3_VTYPE_UINT64 || d->valueType == EV3_VTYPE_DWORD ||
            d->valueType == EV3_VTYPE_SIZE_T) ? 1 : 0;
}
DWORD PropSortDescendingDefault(DWORD id) {
    switch (id) {
        case EV3_PROP_SIZE:
        case EV3_PROP_DATE_MODIFIED:
        case EV3_PROP_DATE_CREATED:
        case EV3_PROP_DATE_ACCESSED:   return 1;
        default: return 0;
    }
}
DWORD PropDefaultWidth(DWORD id) {
    switch (id) {
        case EV3_PROP_NAME:        return 320;
        case EV3_PROP_PATH:
        case EV3_PROP_PARENT_PATH: return 320;
        case EV3_PROP_FULL_PATH:   return 420;
        case EV3_PROP_SIZE:        return 96;
        case EV3_PROP_EXTENSION:   return 80;
        case EV3_PROP_TYPE:        return 110;
        case EV3_PROP_ATTRIBUTES:  return 80;
        default: return 96;
    }
}

/* 索引字段没开时那些列恒为默认值 —— IS_PROPERTY_INDEXED 如实回答 (与窗口路线的
   IS_FILE_INFO_INDEXED 同一个 Fields() 事实源)。 */
DWORD PropIndexed(DWORD id) {
    const EvPipePropDef* d = EvPipePropDefOf(id);
    if (!d) return 0;
    const EvFields f = ev::IndexFields();
    switch (d->field) {
        case 1: return f.size   ? 1 : 0;
        case 2: return f.create ? 1 : 0;
        case 3: return f.modify ? 1 : 0;
        case 4: return f.access ? 1 : 0;
        case 5: return f.attrs  ? 1 : 0;
        default: return 1;
    }
}
DWORD PropFastSort(DWORD id) {
    /* 与执行侧共用 ev_common.h 的映射表: 有引擎排序字段且依赖的索引字段已开 = 能快排。
       回 0 的档对方会提示"未启用快速排序" —— 那是实话, 我们确实排不了这一档。 */
    const EvSortFieldDef* d = EvPipeSortFieldOf(id);
    return (d && EvSortFieldUsable(d, ev::IndexFields())) ? 1 : 0;
}

DWORD PropIdFromName(const std::string& utf8) {
    /* 规范列名不区分大小写; 空格/连字符/下划线都不是语义的一部分
       (date-modified / Date Modified / date_modified 同义) */
    std::string key;
    for (char ch : utf8) {
        if (ch == ' ' || ch == '-' || ch == '_') continue;
        key += (char)((ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a') : ch);
    }
    size_t n = 0;
    const EvPipePropDef* defs = EvPipePropDefs(&n);
    for (size_t i = 0; i < n; ++i) {
        std::string want;
        for (const char* p = defs[i].canonical; *p; ++p) {
            if (*p == ' ' || *p == '-' || *p == '_') continue;
            want += (char)((*p >= 'A' && *p <= 'Z') ? (*p - 'A' + 'a') : *p);
        }
        if (want == key) return defs[i].id;
    }
    return EV3_PROP_INVALID_PROPERTY_ID;
}

/* 结果列表变更代理令牌: 引擎没有"结果集变了"的通知, 只能拿条目数 + 引擎状态拼一个。
   同一条目数下的内容修改检测不到 —— 这点在 说明.md 里写清楚, 不吹成实时监听。 */
long long ResultToken() {
    xjs_engine* e = Eng();
    if (!e) return -1;
    return ((long long)xjs_db_GetFileCount(e) << 3) | (long long)(xjs_db_GetEngineState(e) & 7);
}

/* 处理一条非搜索命令。返回响应状态, out 是响应负载。 */
DWORD HandleCommand(Conn* c, DWORD cmd, Reader& r, std::vector<BYTE>* out) {
    out->clear();
    const EvVersion ver = ev::Version();
    DWORD id = 0;
    std::string s;

    switch (cmd) {
        /* 管道协议版本: 本机真 1.5.0.1423b 实测回 **1** (带 Session 的名字与版本 2 是
           1424b 之后才有的)。我们照 1423b 的口径实现, 所以回 1 —— 回一个更高的号会让
           客户端按我们没实现的新帧格式来解包。 */
        case EV3_CMD_GET_IPC_PIPE_VERSION:   OkDword(*out, 1); return EV3_RESP_OK;
        case EV3_CMD_GET_MAJOR_VERSION:      OkDword(*out, ver.major); return EV3_RESP_OK;
        case EV3_CMD_GET_MINOR_VERSION:      OkDword(*out, ver.minor); return EV3_RESP_OK;
        case EV3_CMD_GET_REVISION:           OkDword(*out, ver.rev);   return EV3_RESP_OK;
        case EV3_CMD_GET_BUILD_NUMBER:       OkDword(*out, ver.build); return EV3_RESP_OK;
        case EV3_CMD_GET_TARGET_MACHINE:     OkDword(*out, EV3_TARGET_MACHINE_X64); return EV3_RESP_OK;
        case EV3_CMD_IS_DB_LOADED:           OkDword(*out, ev::DbLoaded() ? 1u : 0u); return EV3_RESP_OK;

        case EV3_CMD_FIND_PROPERTY_FROM_NAME: {
            if (!r.Rest(&s)) return EV3_RESP_ERROR_BAD_REQUEST;
            const DWORD pid = PropIdFromName(s);
            if (pid == EV3_PROP_INVALID_PROPERTY_ID) { InterlockedIncrement(&g_statReject); return EV3_RESP_ERROR_NOT_FOUND; }
            OkDword(*out, pid);
            return EV3_RESP_OK;
        }
        case EV3_CMD_IS_PROPERTY_INDEXED:
        case EV3_CMD_IS_PROPERTY_FAST_SORT:
        case EV3_CMD_IS_PROPERTY_RIGHT_ALIGNED:
        case EV3_CMD_IS_PROPERTY_SORT_DESCENDING:
        case EV3_CMD_GET_PROPERTY_DEFAULT_WIDTH: {
            id = r.Dword();
            if (r.bad) return EV3_RESP_ERROR_BAD_REQUEST;
            if (cmd == EV3_CMD_IS_PROPERTY_INDEXED)         OkDword(*out, PropIndexed(id));
            else if (cmd == EV3_CMD_IS_PROPERTY_FAST_SORT)  OkDword(*out, PropFastSort(id));
            else if (cmd == EV3_CMD_IS_PROPERTY_RIGHT_ALIGNED) OkDword(*out, PropRightAligned(id));
            else if (cmd == EV3_CMD_IS_PROPERTY_SORT_DESCENDING) OkDword(*out, PropSortDescendingDefault(id));
            else OkDword(*out, EvPipePropDefOf(id) ? PropDefaultWidth(id) : 0);
            return EV3_RESP_OK;
        }
        case EV3_CMD_GET_PROPERTY_NAME:
        case EV3_CMD_GET_PROPERTY_CANONICAL_NAME: {
            /* 本插件只有一份英文规范名, 没有本地化显示名 —— 两个命令回同一个串,
               这不是偷懒: 回一个猜的本地名会让客户端按错的表头去排显示。 */
            id = r.Dword();
            const EvPipePropDef* d = EvPipePropDefOf(id);
            if (r.bad) return EV3_RESP_ERROR_BAD_REQUEST;
            if (!d) { InterlockedIncrement(&g_statReject); return EV3_RESP_ERROR_NOT_FOUND; }
            const std::string n = d->canonical;
            out->assign(n.begin(), n.end());
            return EV3_RESP_OK;
        }
        case EV3_CMD_GET_PROPERTY_TYPE: {
            /* 注意这条回的是**属性类别** (PROPERTY_TYPE_NONE/METADATA/FILE/INDEX/...),
               不是列的值类型 —— 值类型在搜索响应的属性表里逐列给。本插件支持的列全是文件级,
               所以恒回 FILE; 不认得的属性号回 404, 与协议对不存在属性的答法一致。 */
            id = r.Dword();
            if (r.bad) return EV3_RESP_ERROR_BAD_REQUEST;
            if (!EvPipePropDefOf(id)) { InterlockedIncrement(&g_statReject); return EV3_RESP_ERROR_NOT_FOUND; }
            OkDword(*out, 2 /* EVERYTHING3_PROPERTY_TYPE_FILE */);
            return EV3_RESP_OK;
        }
        case EV3_CMD_IS_RESULT_CHANGE: {
            const long long tk = ResultToken();
            if (!c->haveToken) { c->haveToken = true; c->token = tk; OkDword(*out, 0); }
            else { const DWORD ch = (c->token != tk) ? 1u : 0u; c->token = tk; OkDword(*out, ch); }
            return EV3_RESP_OK;
        }
        case EV3_CMD_GET_RUN_COUNT:
        case EV3_CMD_INC_RUN_COUNT: {
            if (!r.Rest(&s)) return EV3_RESP_ERROR_BAD_REQUEST;
            const std::wstring p = EvUtf8ToUtf16(s.c_str(), (int)s.size());
            if (!ev::RunHistoryOn()) { OkDword(*out, 0); return EV3_RESP_OK; }
            OkDword(*out, cmd == EV3_CMD_GET_RUN_COUNT ? ev::RunGet(p) : ev::RunInc(p));
            return EV3_RESP_OK;
        }
        case EV3_CMD_SET_RUN_COUNT: {
            /* 载荷 = 文件名字节 + 尾部 DWORD 次数 (官方 _everything3_set_run_count 的拼法) */
            if (r.n < 4) return EV3_RESP_ERROR_BAD_REQUEST;
            const std::string path((const char*)r.p, r.n - 4);
            DWORD count = 0;
            memcpy(&count, r.p + r.n - 4, 4);
            if (ev::RunHistoryOn()) ev::RunSet(EvUtf8ToUtf16(path.c_str(), (int)path.size()), count);
            return EV3_RESP_OK;
        }
        default:
            /* 18 GET_FOLDER_SIZE / 19-20 文件属性 / 21 查找 / 24 等变更 / 28-29 日志:
               这些要么要按完整路径反查行、要么要长期阻塞等通知, 都不在"能搜出结果"这条主线上。
               明确回 501 而不是给一个看着像真的 0。 */
            InterlockedIncrement(&g_statReject);
            return EV3_RESP_ERROR_INVALID_COMMAND;
    }
}

/* ==================== 连接线程 ==================== */

/* 取消/停止事件即时唤醒, 短等待只用于重判服务闸门。 */
bool WaitForSlot(Conn* c, EvPipeSearch* ps, DWORD budgetMs) {
    const double 开始 = EvPerfNow();
    for (;;) {
        if (连接已取消(c) || !GateOpen()) return false;
        {
            std::lock_guard<std::mutex> lk(ps->reply.mx);
            if (ps->reply.ready) return true;
        }
        const double 剩余 = (double)budgetMs - (EvPerfNow() - 开始);
        if (剩余 <= 0.0) return false;
        const DWORD 等待毫秒 = 剩余 < 25.0 ? (DWORD)剩余 + 1 : 25;
        HANDLE 等待事件[3] = { ps->reply.ev, c->取消事件, g_stopEv };
        const DWORD 结果 = WaitForMultipleObjects(3, 等待事件, FALSE, 等待毫秒);
        if (结果 != WAIT_OBJECT_0 && 结果 != WAIT_TIMEOUT) return false;
    }
}

struct 回复槽守卫 {
    EvPipeSearch& 请求;
    ~回复槽守卫() {
        std::lock_guard<std::mutex> lk(请求.reply.mx);
        请求.reply.abandoned = true;
        if (请求.reply.ev) {
            CloseHandle(请求.reply.ev);
            请求.reply.ev = NULL;
        }
    }
};

void 处理连接(Conn* c) {
    std::vector<BYTE> payload;
    for (;;) {
        if (连接已取消(c) || !GateOpen()) break;
        DWORD hdr[2] = { 0, 0 };
        if (!PipeRead(c, hdr, sizeof(hdr))) break;
        const DWORD cmd  = hdr[0];
        const DWORD size = hdr[1];
        if (size > EV3_MAX_PAYLOAD) {
            std::vector<BYTE> e;
            PutDword(e, 0);
            ReplyFrame(c, EV3_RESP_ERROR_BAD_REQUEST, e);
            break;
        }
        payload.assign(size, 0);
        if (size && !PipeRead(c, payload.data(), size)) break;
        if (连接已取消(c) || !GateOpen()) break;

        if (cmd == EV3_CMD_SEARCH || cmd == EV3_CMD_GET_RESULTS || cmd == EV3_CMD_SORT) {
            EvRequest req;
            std::string why;
            Reader r(payload.data(), payload.size());
            if (!ParseSearchPayload(cmd, r, &req, &why)) {
                /* 形状不对 = 400, 不回一条"看着像空结果"的包: 后者会让客户端以为
                   索引里就是没有, 而真相是它自己发的字节我们不敢解。 */
                NotePipeError(L"IPC3 搜索请求读不懂: " + EvUtf8ToUtf16(why.c_str()));
                InterlockedIncrement(&g_statReject);
                std::vector<BYTE> e;
                PutDword(e, 0);
                if (!ReplyFrame(c, EV3_RESP_ERROR_BAD_REQUEST, e)) break;
                continue;
            }
            if (连接已取消(c) || !GateOpen()) break;
            std::shared_ptr<EvPipeSearch> ps = req.pipe;   /* req 被 move 走之前先接住 */
            std::vector<BYTE> frame;
            {
                回复槽守卫 清理{ *ps };
                {
                    std::lock_guard<std::mutex> lk(ps->reply.mx);
                    ps->reply.bytes.reserve(帧头字节数);   /* 打包耗尽内存时仍能回完整错误帧 */
                    ps->reply.ev = CreateEventW(NULL, FALSE, FALSE, NULL);
                }
                if (!ps->reply.ev) {
                    std::vector<BYTE> e;
                    PutDword(e, 0);
                    ReplyFrame(c, EV3_RESP_ERROR_OUT_OF_MEMORY, e);
                    break;
                }
                const DWORD budget = (DWORD)ev::Config().timeoutMs + 5000;
                ev::Enqueue(std::move(req));
                if (WaitForSlot(c, ps.get(), budget)) {
                    std::lock_guard<std::mutex> lk(ps->reply.mx);
                    frame.swap(ps->reply.bytes);
                }
            }
            if (连接已取消(c)) break;
            if (frame.empty()) {
                /* 超时 = 这一条没跑出结果。回 401 CANCELLED 而不是 500 内存不足:
                   真服务端在"请求被后来的请求顶掉"时回的就是 401, 客户端那条分支是"重试/忽略",
                   而 500 会让对方报"服务端内存不足"并放弃。 */
                NotePipeError(L"IPC3 搜索等待工作线程超时 (回 401 已取消)");
                std::vector<BYTE> e;
                PutDword(e, 0);
                if (!ReplyFrame(c, EV3_RESP_ERROR_CANCELLED, e)) break;
                continue;
            }
            if (!PipeWrite(c, frame.data(), (DWORD)frame.size())) break;
            continue;
        }

        Reader r(payload.data(), payload.size());
        std::vector<BYTE> out;
        const DWORD status = HandleCommand(c, cmd, r, &out);
        InterlockedIncrement(&g_statCmd);
        if (!ReplyFrame(c, status, out)) break;
    }
}

void ConnMain(HANDLE h) {
    Conn c;
    c.h = h;
    c.ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    c.取消事件 = CreateEventW(NULL, TRUE, FALSE, NULL);
    bool 已登记 = false;
    try {
        if (c.ev && c.取消事件) {
            ConnRegister(&c);
            已登记 = true;
            InterlockedIncrement(&g_statConn);
            处理连接(&c);
        }
    } catch (const std::bad_alloc&) {
        InterlockedIncrement(&g_statReject);
    } catch (const std::length_error&) {
        InterlockedIncrement(&g_statReject);
    }
    if (已登记) ConnUnregister(&c);
    if (c.ev) CloseHandle(c.ev);
    if (c.取消事件) CloseHandle(c.取消事件);
    DisconnectNamedPipe(h);
    CloseHandle(h);
    InterlockedDecrement(&g_connLive);
}

/* ==================== 接收线程 ==================== */
/* 每个名字常驻 EV3_SLOTS 个实例一起等连接: 拿到一条就交给连接线程, 立刻把这个槽补建回来。
   槽位数 = 同一瞬间最多有几个客户端在"正在连"与"已交出去但还没补上"之间。
   名字有两个 (带 Session 的 + 不带 Session 的老名字), 见上面 PipeName 的说明。 */
void AcceptMain() {
    struct Slot {
        HANDLE              h       = INVALID_HANDLE_VALUE;
        HANDLE              ev      = NULL;
        OVERLAPPED          ov      = {};
        bool                pending = false;   /* 只有 ERROR_IO_PENDING 才有待回收的完成结果 */
        bool                已连接  = false;
        const std::wstring* name    = NULL;
    };
    const auto 关闭槽 = [](Slot& s) {
        if (s.h != INVALID_HANDLE_VALUE) {
            if (s.pending) {
                CancelIoEx(s.h, &s.ov);
                DWORD 完成字节 = 0;
                GetOverlappedResult(s.h, &s.ov, &完成字节, TRUE);
            }
            DisconnectNamedPipe(s.h);
            CloseHandle(s.h);
            s.h = INVALID_HANDLE_VALUE;
        }
        if (s.ev) { CloseHandle(s.ev); s.ev = NULL; }
        s.ov = {};
        s.pending = false;
        s.已连接 = false;
    };
    struct 连接线程 {
        std::thread 线程;
        std::shared_ptr<std::atomic<bool>> 已结束;
    };
    std::vector<连接线程> 线程表;
    /* 取不到 session id 时两个名字是同一个, 只留一份 (否则同一个名字架 8 个实例没意义) */
    const std::wstring nameSess  = PipeName();
    const std::wstring namePlain = PipeNameLegacy();
    const int kinds = (nameSess == namePlain) ? 1 : 2;
    const std::wstring* nameOf[2] = { &nameSess, &namePlain };
    const int totalSlots = EV3_SLOTS * kinds;
    std::vector<Slot> slots((size_t)totalSlots);

    PSECURITY_DESCRIPTOR psd = NULL;
    SECURITY_ATTRIBUTES  sa  = {};
    {
        /* Everyone 可读写 + 强制标签降到 Low, 否则 Medium 完整性的第三方程序写不进来。 */
        TempSecurityPrivilege sec;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", SDDL_REVISION_1, &psd, NULL)) {
            NotePipeError(L"IPC3: 管道安全描述符建不起来 ( GetLastError=" +
                          std::to_wstring(GetLastError()) + L" ), 命名管道服务未启动");
            return;
        }
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = psd;
        sa.bInheritHandle = FALSE;
        const bool 可监听 = GateOpen();
        for (int i = 0; i < totalSlots; ++i) {
            Slot& s = slots[(size_t)i];
            s.name = nameOf[i / EV3_SLOTS];
            if (可监听) s.h = CreateInstance(&sa, *s.name);
            s.ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        }
    }

    /* 每一轮都重新判定这道闸: 服务被禁用 / 「启用命名管道服务」被关掉时**收掉全部实例**,
       让 v3 客户端的 CreateFile 直接拿到 FILE_NOT_FOUND —— 那才是「服务没在运行」的正确信号。
       注意绝不能靠 PipeStop() 停线程来关门: 宿主禁用插件既不卸载 DLL 也不重跑 Init,
       重新启用同样没有 OnEnabled 回调, 接收线程一旦被 join 掉, 再启用就永远没有管道了
       (本轮实测到的故障: 窗口消息一切正常, 管道名一个实例都不在听)。
       所以闸变了只是收/建实例, 线程本身活到 Shutdown。 */
    bool warned = false;                 /* 建不起来只报一次, 见下面 */
    try {
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_pipeName = (kinds == 2) ? (nameSess + L" / " + namePlain) : nameSess;
        }
        for (;;) {
            if (Stopping()) break;
            ResetEvent(g_wakeEv);
            for (auto it = 线程表.begin(); it != 线程表.end();) {
                if (it->已结束->load(std::memory_order_acquire)) {
                    it->线程.join();
                    it = 线程表.erase(it);
                } else {
                    ++it;
                }
            }
            DWORD lastCreateErr = 0;
            std::wstring failName;
            HANDLE waits[EV3_SLOTS * 2 + 2];
            size_t 槽号[EV3_SLOTS * 2];
            DWORD 等待槽数 = 0;
            if (GateOpen()) {
                for (size_t i = 0; i < slots.size(); ++i) {
                    Slot& s = slots[i];
                    if (!s.pending && !s.已连接) {
                        if (!s.ev) {
                            s.ev = CreateEventW(NULL, TRUE, FALSE, NULL);
                            if (!s.ev) {
                                lastCreateErr = GetLastError();
                                failName = *s.name;
                                关闭槽(s);
                                continue;
                            }
                        }
                        if (s.h == INVALID_HANDLE_VALUE) {
                            s.h = CreateInstance(&sa, *s.name);
                            if (s.h == INVALID_HANDLE_VALUE) {
                                lastCreateErr = GetLastError();
                                failName = *s.name;
                                关闭槽(s);
                                continue;
                            }
                        }
                        ResetEvent(s.ev);
                        s.ov = {};
                        s.ov.hEvent = s.ev;
                        const BOOL ok = ConnectNamedPipe(s.h, &s.ov);
                        const DWORD 连接错误 = ok ? ERROR_SUCCESS : GetLastError();
                        if (ok || 连接错误 == ERROR_PIPE_CONNECTED) {
                            s.已连接 = true;
                            SetEvent(s.ev);
                        } else if (连接错误 == ERROR_IO_PENDING) {
                            s.pending = true;
                        } else {
                            lastCreateErr = 连接错误;
                            failName = *s.name;
                            关闭槽(s);
                            continue;
                        }
                    }
                    waits[等待槽数] = s.ev;
                    槽号[等待槽数++] = i;
                }
            } else {
                for (Slot& s : slots) 关闭槽(s);
            }
            waits[等待槽数] = g_wakeEv;
            waits[等待槽数 + 1] = g_stopEv;
            if (等待槽数 == 0 && lastCreateErr != 0 && !warned) {
                warned = true;
                NotePipeError(L"IPC3: 管道实例建不起来 ( 名字 " + failName + L", GetLastError=" +
                              std::to_wstring((unsigned long long)lastCreateErr) +
                              L" ) —— 多半是另一个同类协议服务正在运行");
            } else if (等待槽数 > 0) {
                warned = false;
            }
            /* 即使已有监听挂起, 无客户端请求时也必须重判配置。 */
            const DWORD r = WaitForMultipleObjects(等待槽数 + 2, waits, FALSE, 2000);
            if (Stopping()) break;
            if (r >= WAIT_OBJECT_0 + 等待槽数) continue;
            if (!GateOpen()) continue;
            Slot& s = slots[槽号[r - WAIT_OBJECT_0]];
            if (s.pending) {
                DWORD got = 0;
                if (!GetOverlappedResult(s.h, &s.ov, &got, FALSE)) {
                    关闭槽(s);
                    continue;
                }
                s.pending = false;
                s.已连接 = true;
            }
            if (InterlockedCompareExchange(&g_connLive, 0, 0) >= EV3_MAX_CONN) {
                关闭槽(s);
                continue;
            }
            const HANDLE h = s.h;
            InterlockedIncrement(&g_connLive);
            bool 已启动 = false;
            try {
                auto 已结束 = std::make_shared<std::atomic<bool>>(false);
                连接线程 记录;
                记录.已结束 = 已结束;
                线程表.push_back(std::move(记录));
                线程表.back().线程 = std::thread([h, 已结束] {
                    ConnMain(h);
                    已结束->store(true, std::memory_order_release);
                });
                已启动 = true;
            } catch (const std::bad_alloc&) {
            } catch (const std::length_error&) {
            } catch (const std::system_error&) {
            }
            if (!已启动) {
                if (!线程表.empty() && !线程表.back().线程.joinable()) 线程表.pop_back();
                InterlockedDecrement(&g_connLive);
                关闭槽(s);
                NotePipeError(L"IPC3: 连接线程起不来 (资源不足?)");
                continue;
            }
            s.h = INVALID_HANDLE_VALUE;   /* 已完成连接的句柄交给线程, 槽只复用完成后的 ov */
            s.已连接 = false;
        }
    } catch (const std::bad_alloc&) {
        InterlockedIncrement(&g_statReject);
    } catch (const std::length_error&) {
        InterlockedIncrement(&g_statReject);
    }

    InterlockedExchange(&g_stopping, 1);
    SetEvent(g_stopEv);
    取消全部连接();
    for (Slot& s : slots) 关闭槽(s);
    for (连接线程& 记录 : 线程表) 记录.线程.join();
    if (psd) LocalFree(psd);
    { std::lock_guard<std::mutex> lk(g_mx); g_pipeName.clear(); }
}

}  /* namespace */

/* ==================== 对外接缝 ==================== */

namespace ev {

void PipeStart() {
    if (InterlockedCompareExchange(&g_running, 0, 0) != 0) return;
    InterlockedExchange(&g_stopping, 0);
    if (!g_wakeEv) g_wakeEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_stopEv) g_stopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_wakeEv || !g_stopEv) {
        InterlockedExchange(&g_stopping, 1);
        if (g_wakeEv) { CloseHandle(g_wakeEv); g_wakeEv = NULL; }
        if (g_stopEv) { CloseHandle(g_stopEv); g_stopEv = NULL; }
        NotePipeError(L"IPC3: 唤醒或停止事件创建失败");
        return;
    }
    InterlockedExchange(&g_running, 1);
    try {
        g_accept = std::thread(AcceptMain);
        return;
    } catch (const std::bad_alloc&) {
    } catch (const std::system_error&) {
    }
    InterlockedExchange(&g_stopping, 1);
    InterlockedExchange(&g_running, 0);
    CloseHandle(g_wakeEv);
    g_wakeEv = NULL;
    CloseHandle(g_stopEv);
    g_stopEv = NULL;
    NotePipeError(L"IPC3: 接收线程起不来");
}

/* 只是叫醒接收线程重新判定闸门; 不停线程、不 join。禁用/启用与改「启用命名管道服务」都走这里。 */
void PipeRecheck() {
    if (InterlockedCompareExchange(&g_running, 0, 0) == 0) return;
    if (g_wakeEv) SetEvent(g_wakeEv);
}

void PipeStop() {
    InterlockedExchange(&g_stopping, 1);
    if (g_stopEv) SetEvent(g_stopEv);
    if (g_wakeEv) SetEvent(g_wakeEv);
    取消全部连接();
    if (g_accept.joinable()) g_accept.join();
    if (g_wakeEv) { CloseHandle(g_wakeEv); g_wakeEv = NULL; }
    if (g_stopEv) { CloseHandle(g_stopEv); g_stopEv = NULL; }
    InterlockedExchange(&g_running, 0);
}

/* 唯一工作线程上调: 两条传输路线共用 QueryCore, 只有打包与交接不同。 */
void PipeServeQuery(const EvRequest& req) {
    try {
        ServeSearchOnWorker(req, Config());
        return;
    } catch (const std::length_error&) {
    } catch (const std::bad_alloc&) {
    }
    InterlockedIncrement(&g_statReject);
    ReplyToSlot(req.pipe, EV3_RESP_ERROR_OUT_OF_MEMORY, {});
}

std::wstring PipeStatusText() {
    std::wstring nm;
    std::wstring err;
    { std::lock_guard<std::mutex> lk(g_mx); nm = g_pipeName; err = g_lastError; }
    const bool running = InterlockedCompareExchange(&g_running, 0, 0) != 0;
    const bool gated   = InterlockedCompareExchange(&g_gated, 0, 0) != 0;
    std::wstring t = std::wstring(L" | 管道 IPC3: ") +
                     (running ? (gated ? L"闸门关(禁用或开关未启)" : L"监听中") : L"未启动");
    if (!nm.empty()) t += L"·" + nm;
    t += L" | 连接 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statConn, 0, 0)) +
         L" 次 / 搜索 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statSearch, 0, 0)) +
         L" 次 / 其他命令 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statCmd, 0, 0)) +
         L" 次 / 明确拒绝 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statReject, 0, 0)) + L" 次";
    const long live = InterlockedCompareExchange(&g_connLive, 0, 0);
    if (live > 0) t += L" (当前 " + std::to_wstring((long long)live) + L" 条在连)";
    if (!err.empty()) t += L" | 管道最近: " + err;
    return t;
}

}  /* namespace ev */
