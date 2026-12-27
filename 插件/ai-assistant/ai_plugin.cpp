/*
 * ai_plugin.cpp — 插件边界: GetInfo / Init / Shutdown / OnCommand / OnPanelEvent / OnEvent。
 * 宿主全局指针定义也在此 (Init 时存下, 指针终身有效)。
 * 面板接管口径 (Qt 原生面板): 插件在宿主给的 QWidget 容器里直接建控件树 —
 * 宿主只发 OPEN/RESIZE/CLOSE 三种事件 (鼠标/键盘/IME 转发与位图交付均已不适用)。
 */
#include "ai_assistant.h"
#include "ai_panel_qt.h"

const XjsPluginHost* g_host = NULL;
XjsPluginCtx*        g_ctx  = NULL;
unsigned             g_uiThread = 0;

#pragma comment(lib, "winhttp.lib")

/* ==================== 插件导出面 ==================== */

static const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    /* 版本与 manifest "版本" 同步维护: 宿主当前只消费 abiVersion/id, 但任何未来按
       GetInfo 版本显示/比对的改动拿到陈旧假版本都是维护陷阱 */
    static const XjsPluginInfo info = { XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "ai-assistant", "2.16.1" };
    return &info;
}

static int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host) {
    g_ctx = ctx;
    g_host = host;
    g_uiThread = GetCurrentThreadId();
    if (!HOST_PANEL_OK) return XJS_PLUGIN_ERR_FAIL;   /* 旧宿主 (无 v4 Panel* 表) = 干净失败 */
    ApiResolveAll();   /* 名称式扩展 API 一次性解析 (旧宿主 = 全 NULL, 代办工具报不支持) */
    AgentToolInit();
    BuildInstructions();   /* 系统提示词 = 常驻骨架 + 引擎内嵌 Lua 规范全文附录 (进程一次) */
    if (!AiMsgWndCreate()) return XJS_PLUGIN_ERR_FAIL;
    if (g_host->Subscribe) g_host->Subscribe(g_ctx, XJS_PLUGIN_EVT_SKIN);   /* 换肤 → 重推调色 */
    return XJS_PLUGIN_OK;
}

/* 在途/孤儿作业统一收尾 (abort → 并发关句柄打断读 → 宽限内 join) */
static std::vector<AiJob*> s_abandoned;   /* 宽限到点 detach 的作业对象留活: worker 脱离后仍引用它收尾 */
static void AbortAndJoinAll(ULONGLONG graceMs) {
    std::vector<AiJob*> all = s_orphans;
    s_orphans.clear();
    for (auto& s : g_sess)
        if (s.inUse && s.job) { all.push_back(s.job); s.job = NULL; }
    ULONGLONG deadline = GetTickCount64() + graceMs;
    for (AiJob* j : all) {
        InterlockedExchange(&j->abort, 1);
        EnterCriticalSection(&j->cs);
        if (j->hReq) { WinHttpCloseHandle(j->hReq); j->hReq = NULL; }
        LeaveCriticalSection(&j->cs);
    }
    for (AiJob* j : all) {
        bool detached = false;
        if (j->th) {
            while (j->th->joinable()) {
                EnterCriticalSection(&j->cs);
                bool done = j->state != 0;
                LeaveCriticalSection(&j->cs);
                if (done) { j->th->join(); break; }
                if (GetTickCount64() > deadline) { j->th->detach(); detached = true; break; }   /* 宽限到点放弃等收尾 */
                Sleep(30);
            }
            delete j->th;
            j->th = NULL;
        }
        if (detached) { s_abandoned.push_back(j); continue; }   /* worker 仍在跑且会解引用 j — delete = 写已释放内存
                                                                   (OnHostGone 路径进程未必退出; 泄漏一个作业换确定性) */
        delete j;
    }
}

static void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx) {
    (void)ctx;
    static bool s_fini = false;
    if (s_fini) return;
    s_fini = true;
    AbortAndJoinAll(2000);   /* SDK 契约: Shutdown 时线程必须已收尾 (宽限 2 秒) */
    RenameJoin(2000);        /* 一句话解析线程 (与作业同口径, 消息窗口销毁前收) */
    AgentToolShutdown();     /* 在途工具线程已 join, 结果对象安全销毁 */
    for (auto& s : g_sess)
        if (s.inUse) SessClose(&s);   /* 保存会话 + 销毁 Qt 面板 */
    AiBridgeShutdown();      /* 收尾在途接口测试线程 (DestroyWindow(g_msgwnd) 前) */
    if (g_msgwnd) { DestroyWindow(g_msgwnd); g_msgwnd = NULL; }
    /* 消息窗类必须注销: DLL 卸载后类仍登记旧 WndProc, 下次加载新建消息窗
       会回调已卸载模块 (c000041d)。类当初用宿主 HINSTANCE 注册, 这里同源注销。 */
    UnregisterClassW(L"XjsAiAssistantMsg", GetModuleHandleW(NULL));
}

static void XJS_PLUGIN_CALL XjsPlugin_OnCommand(XjsPluginCtx* ctx, const char* cmdIdUtf8,
                                                XjsWindowToken window, const int* fileIds, int count, int kind) {
    (void)ctx; (void)fileIds; (void)count; (void)kind;
    if (!g_host || !cmdIdUtf8) return;
    if (strcmp(cmdIdUtf8, "open-panel") == 0)
        g_host->PanelOpen(g_ctx, window);   /* 状态栏"AI 助手" → 接管预览面板 (OPEN 事件随后送达) */
#ifdef AI_QT_PANEL
    /* 回归设施（宿主 --grab-ai 抓帧）：载入最近一条历史会话。 */
    else if (strcmp(cmdIdUtf8, "dev-load-conv") == 0)
        QtPanelDevLoadLatest(SessByTok(window));
    else if (strncmp(cmdIdUtf8, "dev-mermaid-", 12) == 0)
        QtPanelDevShowMermaid(SessByTok(window), cmdIdUtf8 + 12);
    else if (strcmp(cmdIdUtf8, "dev-expand-tools") == 0)
        QtPanelDevExpandTools(SessByTok(window));
#endif
}

static void XJS_PLUGIN_CALL XjsPlugin_OnPanelEvent(XjsPluginCtx* ctx, XjsWindowToken window,
                                                   const XjsPanelEvent* ev) {
    (void)ctx;
    if (!ev || ev->structSize < sizeof(XjsPanelEvent)) return;
    switch (ev->type) {
        case XJS_PANEL_OPEN: {
            AiSess* s = SessByTok(window);
            if (!s) s = SessFree();
            if (!s) return;
            SessOpen(s, window, ev->serial, ev->w, ev->h, ev->scale);
            return;
        }
        case XJS_PANEL_CLOSE: {
            AiSess* s = SessByTok(window);
            if (s) SessClose(s);
            return;
        }
        case XJS_PANEL_RESIZE: {
            AiSess* s = SessByTok(window);
            if (!s) return;
            s->serial = ev->serial;
            s->w = ev->w;
            s->h = ev->h;
            s->scale = ev->scale > 0 ? ev->scale : 1.0f;
            QtPanelSync(s);   /* 容器几何由宿主同步；这里只补状态/滚动 */
            return;
        }
        /* 宿主转发来的其它面板事件 (鼠标/焦点等) 由 Qt 控件树自行处理, 忽略 */
        default:
            return;
    }
}

/* 事件订阅: 皮肤变化 → 会话重取皮肤并重推调色 (前端 CSS 变量即时跟随) */
static void XJS_PLUGIN_CALL XjsPlugin_OnEvent(XjsPluginCtx* ctx, int eventType,
                                              XjsWindowToken window, void* result) {
    (void)ctx; (void)result;
    if (eventType != XJS_PLUGIN_EVT_SKIN) return;
    if (window == 0) {   /* 进程级广播: 全部活跃会话重取 */
        for (auto& s : g_sess)
            if (s.inUse && QtPanelActive(&s)) { SessLoadSkinOf(&s); WebPushSkin(&s); }
        return;
    }
    AiSess* s = SessByTok(window);
    if (s && QtPanelActive(s)) {
        SessLoadSkinOf(s);
        WebPushSkin(s);
    }
}

/* 固定导出: OnHostGone (引擎尚未销毁的最后通知; 只收线程, 窗口/环境留给随后的 Shutdown) */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnHostGone(XjsPluginCtx* ctx) {
    (void)ctx;
    AbortAndJoinAll(2000);
    RenameJoin(2000);
}

/* ==================== 一句话解析 (batch-rename 的服务端) ====================
 * 契约与提示词唯一事实源 = batch-rename 侧的 工程口径\batch-rename一句话提示词.md。
 * 线程: 收信口在 UI 线程只登记任务号立刻返回; HTTP/SSE/重试全在 worker;
 *       完成后 PostMessage(g_msgwnd, XJS_AI_RENAMEDONE) 回 UI 线程反向 msg.send。
 * 预算: 45s = 整次解析墙钟总预算 (含全部重试), 一个 deadline, 重试只花剩余额度。 */

static const wchar_t* kRenamePrompt = LR"XJS(【角色】你是蜗牛快搜「批量重命名」插件的一句话解析器：把用户的中文口语翻译成
批量重命名规则链 JSON。你不执行任何改名，只产出规则草稿；真正改名由插件逐行
预览、经用户确认后执行。规则必须对整批排队文件通用，不许针对单个样本名写死。

【输出】只输出一个 JSON 对象：不要 Markdown 代码围栏、不要任何解释文字。
形状 = {"版本":1,"规则":[…],"假设":[…],"错误":null}

【规则链语义】
- 规则按数组顺序依次生效，顺序 = 用户话里的先后（"先删空格再加上日期" = 先 查找替换 再 插入日期）。
- 每条只填用到的键；没填的键用插件默认值。凡是用户没明说、由你定下的取值（尤其：日期来源映射、日期格式、分隔符、放开头还是末尾）必须逐条写进「假设」。
- 查找替换天然条件性：匹配不到的行保持原名，不要为此发明任何条件机制。
- 文件夹通常没有扩展名；「替换扩展名」会波及文件夹，用户没点名扩展名需求就不产这条。

【十种规则】类型键 = "类型"，取值必须是列出的枚举之一：
1. {"类型":"查找替换","查找":"…","替换为":"…","正则":false,"敏感":false,"范围":"文件名|扩展名|整名"}
   正则=true 时「查找」是 ECMAScript 正则、「替换为」可用 $1..$9 引用捕获组；
   替换是"全部出现都替换"。「替换为」留空 = 删除「查找」内容。「敏感」=区分大小写。
2. {"类型":"加序号","位置":"开头|末尾","起始":1,"步长":1,"补零":1,"分隔符":"_","每目录":false}
   编号顺序 = 窗口队列顺序；"按时间/大小排序编号"表达不了（走「错误」）。
   补零 = 位数（1 = 不补零；"001"→3，"01"→2）。
3. {"类型":"插入日期","来源":"修改时间|创建时间|今天","格式":"yyyyMMdd","位置":"开头|末尾","分隔符":"_"}
   格式 token：yyyy yy MM dd HH mm ss M d H m s，其余字符原样保留。
   用户没说格式 → 用 yyyyMMdd 并写进假设；"拍摄日期/照片日期"按"修改时间"并写进假设。
4. {"类型":"大小写","风格":"大写|小写|词首大写|扩展名小写"}
5. {"类型":"删除字符","方式":"前N|后N|从第N起删M","N":3,"M":2}
6. {"类型":"前后缀","前缀":"","后缀":"-备份"}
7. {"类型":"替换扩展名","新扩展名":"jpg"}（留空 = 不改；用户没提扩展名就不产这条）
8. {"类型":"交换两侧","分隔符":" - ","中间文字":" - "}
   只交换第一处分隔符两侧；「中间文字」= 交换后放中间的文字，没说就与「分隔符」相同。
9. {"类型":"截取保留","方式":"前N|后N|从第N起M个","N":10,"M":5}
10. {"类型":"插入文件夹名","位置":"开头|末尾","分隔符":"_"}

【硬性约束】
- 正则方言 = std::wregex ECMAScript：支持 ? * + {n,m} [] () | ^ $ 与前瞻 (?=…)(?!…)；
  禁止后行断言 (?<=)(?<!)；禁止 \p{…}（中文字符类写 [\u4e00-\u9fa5]，数字 [0-9]，字母 [A-Za-z]）；
  禁止嵌套量词回溯炸弹形态（如 (.+)+ 、(\d+)* 、.*.* 连用）。
- 产出的一切字面量不得包含 \ / : * ? " < > |，不得以点或空格结尾。
- 数字要解析中文（二十→20，"补零到三位"→补零:3）。
- 十种类型之外的任何意图（移动/删除文件/逐个指派名字/按条件筛选整条规则）一律不产出 → 走「错误」。
- 字面量边界参考样本文件名：样本一致显示「-副本」「(副本)」「_副本」这类定界形态时，把定界符一并收进「查找」内容，并写进「假设」（例："已把『-副本』连横线一起删掉"）。

【读不懂 = 报错，绝不猜】整句或关键片段读不懂时输出 {"版本":1,"规则":[],"假设":[],"错误":"人话原因（指出卡在哪）"}。宁可报错，不许编造一条意思不对的规则。

【请求不完整】若【本次请求】的原句是空占位符、或样本文件名一行都没有：回 {"版本":1,"规则":[],"假设":[],"错误":"请求不完整：缺少原句/样本文件名"}。不要输出散文向对方要数据，也不要拿占位符编规则。

【示例】
原句：把文件名里的"副本"都删掉，然后在末尾加上"-整理"
样本：报告-副本.docx / 照片-副本(2).jpg / 笔记.docx
→ {"版本":1,"规则":[{"类型":"查找替换","查找":"副本","替换为":""},{"类型":"前后缀","后缀":"-整理"}],"假设":[],"错误":null}

原句：统一改成小写，再按 001 开始编号放前面
样本：IMG_001.JPG / IMG_002.JPG
→ {"版本":1,"规则":[{"类型":"大小写","风格":"小写"},{"类型":"加序号","位置":"开头","起始":1,"补零":3}],"假设":["编号与原名之间用下划线分隔"],"错误":null}

原句：文件名前面加上拍摄日期，格式像 2024年03月
样本：DSC0001.jpg / DSC0002.jpg
→ {"版本":1,"规则":[{"类型":"插入日期","来源":"修改时间","格式":"yyyy年MM月","位置":"开头","分隔符":"_"}],"假设":["「拍摄日期」按文件修改时间处理"],"错误":null}

原句：把「作者 - 标题」换成「标题 - 作者」
样本：鲁迅 - 朝花夕拾.txt / 张爱玲 - 倾城之恋.txt
→ {"版本":1,"规则":[{"类型":"交换两侧","分隔符":" - ","中间文字":" - "}],"假设":[],"错误":null}

原句：去掉括号和括号里面的内容
样本：视频(高清版).mp4 / 备份（旧）.zip
→ {"版本":1,"规则":[{"类型":"查找替换","查找":"[（(][^（）)]*[）)]","替换为":"","正则":true}],"假设":[],"错误":null}

原句：帮我把名字改好看一点
→ {"版本":1,"规则":[],"假设":[],"错误":"没有说具体怎么改（删什么、加什么、什么格式），说不出来"}
)XJS";

struct RenameDone {
    int task = 0;
    std::wstring text, err, detail;
    long long inTok = 0, outTok = 0;
};

struct RenameJob {
    std::thread* th = NULL;
    HINTERNET hReq = NULL;
    volatile LONG abort = 0;
    volatile LONG done = 0;
    int task = 0;
    ULONGLONG t0 = 0;
    std::string hostA, pathA, keyA, body8;
    INTERNET_PORT port = 443;
    bool secure = true;
};

static RenameJob* g_rj = NULL;                 /* 同一时刻只跑一条解析 (§5.3 并发槽) */
static int g_rjTask = 0;
static volatile LONG g_rjBusy = 0;
static SRWLOCK g_rjLock = SRWLOCK_INIT;

/* UTF-8 + JSON 转义 */
static std::string RenameEsc(const std::wstring& s) {
    std::string u = U8(s), o;
    for (char c : u) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", (unsigned int)(unsigned char)c); o += b; }
        else o += c;
    }
    return o;
}
static int RenameReply(char* buf, int cap, const std::string& j) {
    if (!buf || cap <= 0) return (int)j.size();   /* SDK: buf==NULL/cap==0 = 只报所需长度 */
    int n = (int)j.size();
    if (n > cap - 1) n = cap - 1;
    memcpy(buf, j.c_str(), (size_t)n);
    return n;
}
static std::wstring RenameStripFence(std::wstring t) {
    std::wstring s = TrimW(t);
    if (s.size() >= 3 && s.compare(0, 3, L"```") == 0) {
        size_t nl = s.find(L'\n');
        if (nl != std::wstring::npos) s = s.substr(nl + 1);
        size_t end = s.rfind(L"```");
        if (end != std::wstring::npos) s = s.substr(0, end);
        s = TrimW(s);
    }
    return s;
}

/* worker: 一次式 Responses 调用 + SSE, 45s 墙钟预算 (重试只花剩余额度) */
static void RenameWorker(RenameJob* rj) {
    std::wstring text, err, detail;
    long long uin = 0, uout = 0;
    wchar_t whost[512] = {};
    MultiByteToWideChar(CP_UTF8, 0, rj->hostA.c_str(), -1, whost, 512);
    wchar_t wpath[1024] = {};
    MultiByteToWideChar(CP_UTF8, 0, rj->pathA.c_str(), -1, wpath, 1024);
    HINTERNET hs = WinHttpOpen(L"snail-quicksearch-ai-assistant", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!hs) hs = WinHttpOpen(L"snail-quicksearch-ai-assistant", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    HINTERNET hc = NULL;
    if (hs) hc = WinHttpConnect(hs, whost, rj->port, 0);
    if (!hc) {
        err = L"模型错误"; detail = L"网络初始化失败";
    } else {
        for (int attempt = 0; attempt <= 2 && err.empty(); attempt++) {
            ULONGLONG now = GetTickCount64();
            ULONGLONG spent = now - rj->t0;
            if (spent + 5000 >= 45000) { err = L"超时"; detail = L"等待模型超时（45 秒）"; break; }
            DWORD remain = (DWORD)(45000 - spent);
            WinHttpSetTimeouts(hs, 8000, 8000, 8000, (int)std::min<DWORD>(remain, 45000));
            HINTERNET hr = WinHttpOpenRequest(hc, L"POST", wpath, NULL, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              rj->secure ? WINHTTP_FLAG_SECURE : 0);
            if (!hr) { err = L"模型错误"; detail = L"请求创建失败"; break; }
            AcquireSRWLockExclusive(&g_rjLock);
            rj->hReq = hr;
            ReleaseSRWLockExclusive(&g_rjLock);
            std::wstring hdr = L"Content-Type: application/json\r\nAuthorization: Bearer " + W8(rj->keyA.c_str());
            BOOL sent = WinHttpAddRequestHeaders(hr, hdr.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD) &&
                        WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                           (LPVOID)rj->body8.data(), (DWORD)rj->body8.size(),
                                           (DWORD)rj->body8.size(), 0) &&
                        WinHttpReceiveResponse(hr, NULL);
            if (InterlockedCompareExchange(&rj->abort, 0, 0)) {
                AcquireSRWLockExclusive(&g_rjLock);
                if (rj->hReq == hr) rj->hReq = NULL;
                ReleaseSRWLockExclusive(&g_rjLock);
                WinHttpCloseHandle(hr);
                break;
            }
            if (!sent) {
                AcquireSRWLockExclusive(&g_rjLock);
                if (rj->hReq == hr) rj->hReq = NULL;
                ReleaseSRWLockExclusive(&g_rjLock);
                WinHttpCloseHandle(hr);
                if (attempt >= 2) { err = L"模型错误"; detail = L"连接失败"; break; }
                Sleep(attempt ? 1200 : 600);
                continue;
            }
            DWORD status = 0, sz = sizeof(status);
            WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sz, NULL);
            if (status != 200) {
                char eb[512] = {};
                DWORD erd = 0, eofc = 0;
                while (erd < sizeof(eb) - 1 && WinHttpReadData(hr, eb + erd, sizeof(eb) - 1 - erd, &eofc) && eofc)
                    erd += eofc;
                AcquireSRWLockExclusive(&g_rjLock);
                if (rj->hReq == hr) rj->hReq = NULL;
                ReleaseSRWLockExclusive(&g_rjLock);
                WinHttpCloseHandle(hr);
                if ((status == 429 || (status >= 500 && status <= 599)) && attempt < 2) {
                    Sleep(attempt ? 1200 : 600);
                    continue;
                }
                err = L"模型错误";
                std::string body8s(eb, erd);
                detail = body8s.empty() ? (L"上游 HTTP " + std::to_wstring(status))
                                        : (L"上游 HTTP " + std::to_wstring(status) + L"：" + W8(body8s.c_str()));
                break;
            }
            /* SSE: 只收 output_text.delta; completed/incomplete 收尾并取 usage */
            std::string buf;
            bool okStream = true;
            for (;;) {
                if (InterlockedCompareExchange(&rj->abort, 0, 0)) { okStream = false; break; }
                if (GetTickCount64() - rj->t0 > 45000) { err = L"超时"; detail = L"等待模型超时（45 秒）"; okStream = false; break; }
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(hr, &avail)) { okStream = false; break; }
                if (!avail) break;
                std::string chunk((size_t)avail, 0);
                DWORD rd = 0;
                if (!WinHttpReadData(hr, &chunk[0], avail, &rd)) { okStream = false; break; }
                chunk.resize(rd);
                buf += chunk;
                if (buf.size() > (size_t)16 * 1024 * 1024) { okStream = false; break; }
                size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    std::string ln = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                    if (ln.rfind("data:", 0) != 0) continue;
                    std::string payload = ln.substr(5);
                    while (!payload.empty() && payload[0] == ' ') payload.erase(0, 1);
                    if (payload == "[DONE]") continue;
                    Jv ev = JsonParseW(W8(payload.c_str()));
                    if (ev.t != 5) continue;
                    std::wstring type = ev.S(L"type");
                    if (type == L"response.output_text.delta") {
                        const Jv* d = ev.Get(L"delta");
                        if (d) text += (d->t == 3 ? d->str : (d->t == 5 ? d->S(L"text") : L""));
                    } else if (type == L"response.completed" || type == L"response.incomplete") {
                        const Jv* rsp = ev.Get(L"response");
                        if (rsp && rsp->t == 5) {
                            const Jv* u = rsp->Get(L"usage");
                            if (u && u->t == 5) {
                                const Jv* i = u->Get(L"input_tokens");
                                const Jv* o = u->Get(L"output_tokens");
                                if (i && i->t == 2) uin = (long long)i->num;
                                if (o && o->t == 2) uout = (long long)o->num;
                            }
                        }
                        okStream = false;
                        goto streamEnd;
                    } else if (type == L"response.failed" || type == L"error") {
                        err = L"模型错误"; detail = L"模型返回了错误事件";
                        okStream = false;
                        goto streamEnd;
                    }
                }
            }
        streamEnd:
            AcquireSRWLockExclusive(&g_rjLock);
            if (rj->hReq == hr) rj->hReq = NULL;
            ReleaseSRWLockExclusive(&g_rjLock);
            WinHttpCloseHandle(hr);
            if (!err.empty()) break;
            if (okStream && text.empty()) {
                if (attempt >= 2) { err = L"模型错误"; detail = L"模型返回空内容"; break; }
                Sleep(attempt ? 1200 : 600);
                continue;   /* 重试只花剩余额度 (deadline 检查在循环顶) */
            }
            break;
        }
    }
    if (hs) WinHttpCloseHandle(hs);
    if (!err.empty()) text.clear();
    else {
        text = RenameStripFence(text);
        if (text.empty()) { err = L"模型错误"; detail = L"模型返回空内容"; }
    }
    RenameDone* d = new RenameDone();
    d->task = rj->task;
    d->text = text;
    d->err = err;
    d->detail = detail;
    d->inTok = uin;
    d->outTok = uout;
    /* 收尾顺序 = 先 done 后 busy: done 是"可收尸"的闸, busy 是"可接新单"的闸。
       反过来 (先 busy 后 done) 会让 UI 线程看到 busy=0 时上一单还没标 done → 收不了尸还得等下轮;
       先 done 则收尸与接单都看到同一份完成态 (worker 此后不再碰 rj 的字段) */
    InterlockedExchange(&rj->done, 1);
    InterlockedExchange(&g_rjBusy, 0);
    if (!g_msgwnd || !PostMessageW(g_msgwnd, XJS_AI_RENAMEDONE, 0, (LPARAM)d)) delete d;
}

/* UI 线程 (g_msgwnd XJS_AI_RENAMEDONE): 反向 msg.send 把结果推回 batch-rename */
void RenameDoneDrain(void* p) {
    RenameDone* d = (RenameDone*)p;
    if (!d) return;
    std::string j;
    if (!d->err.empty()) {
        j = "{\"契约\":1,\"动作\":\"解析结果\",\"任务\":" + std::to_string(d->task)
          + ",\"错误\":\"" + RenameEsc(d->err) + "\",\"说明\":\"" + RenameEsc(d->detail) + "\"}";
    } else {
        j = "{\"契约\":1,\"动作\":\"解析结果\",\"任务\":" + std::to_string(d->task)
          + ",\"文本\":\"" + RenameEsc(d->text) + "\""
          + ",\"用量\":{\"输入\":" + std::to_string(d->inTok) + ",\"输出\":" + std::to_string(d->outTok) + "}}";
    }
    if (g_api.msgSend) g_api.msgSend(g_ctx, "batch-rename", j.c_str(), NULL, 0);
    delete d;
}

/* Shutdown/OnHostGone: 收尾解析线程 (SDK 契约: Shutdown 时线程必须已收尾) */
void RenameJoin(ULONGLONG graceMs) {
    RenameJob* rj = g_rj;
    if (!rj) return;
    g_rj = NULL;
    InterlockedExchange(&rj->abort, 1);
    AcquireSRWLockExclusive(&g_rjLock);
    if (rj->hReq) { WinHttpCloseHandle(rj->hReq); rj->hReq = NULL; }
    ReleaseSRWLockExclusive(&g_rjLock);
    ULONGLONG dl = GetTickCount64() + graceMs;
    bool detached = false;
    if (rj->th) {
        while (rj->th->joinable()) {
            if (InterlockedCompareExchange(&rj->done, 1, 1)) { rj->th->join(); break; }
            if (GetTickCount64() > dl) { rj->th->detach(); detached = true; break; }
            Sleep(30);
        }
        delete rj->th;
        rj->th = NULL;
    }
    if (!detached) delete rj;   /* 脱离后 worker 仍解引用 rj: 泄漏一个作业换确定性 (与既有 abandon 同口径) */
}

/* 收信口 (§5.2): 只接受 batch-rename; 立刻返回任务号, HTTP 在 worker */
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_OnPluginMessage(
    XjsPluginCtx* ctx, const char* fromIdUtf8, const char* jsonUtf8, char* buf, int cap) {
    (void)ctx;
    if (!fromIdUtf8 || strcmp(fromIdUtf8, "batch-rename") != 0)
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"未知来源\"}");
    if (!jsonUtf8 || !*jsonUtf8)
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"空载荷\"}");
    Jv v = JsonParseW(W8(jsonUtf8));
    if (v.t != 5)
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"载荷不是 JSON 对象\"}");
    const Jv* ver = v.Get(L"契约");
    if (!ver || ver->t != 2 || (int)ver->num != 1)
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"契约版本不匹配\"}");
    std::wstring act = v.S(L"动作");
    if (act == L"探测") {
        AiProfile* p = CfgActive();
        bool ok = p && !p->apiKey.empty() && !p->baseUrl.empty();
        std::string j = ok ? "{\"契约\":1,\"可用\":true,\"说明\":\"\"}"
                           : "{\"契约\":1,\"可用\":false,\"说明\":\"AI 助手还没有配置模型接口\"}";
        return RenameReply(buf, cap, j);
    }
    if (act != L"解析")
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"未知动作\"}");
    std::wstring sentence = TrimW(v.S(L"原句"));
    if (sentence.empty())
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"缺少原句\"}");
    const Jv* samples = v.Get(L"样本");
    if (!samples || samples->t != 4 || samples->arr.empty() || samples->arr.size() > 20)
        return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"样本必须是 1..20 条\"}");
    std::vector<std::wstring> leaves;
    for (auto& e : samples->arr) {
        std::wstring s = TrimW(e.t == 3 ? e.str : L"");
        if (s.empty())
            return RenameReply(buf, cap, "{\"契约\":1,\"错误\":\"参数\",\"说明\":\"样本里有空文件名\"}");
        leaves.push_back(s);
    }
    int nFiles = 0, nDirs = 0;
    if (const Jv* q = v.Get(L"排队")) {
        if (q->t == 5) {
            if (const Jv* f = q->Get(L"文件")) if (f->t == 2) nFiles = (int)f->num;
            if (const Jv* d = q->Get(L"文件夹")) if (d->t == 2) nDirs = (int)d->num;
        }
    }
    AiProfile* p = CfgActive();
    if (!p || p->apiKey.empty() || p->baseUrl.empty()) {
        std::string j = "{\"契约\":1,\"任务\":0,\"错误\":\"未配置\",\"说明\":\"AI 助手还没有配置模型接口\"}";
        return RenameReply(buf, cap, j);
    }
    if (InterlockedCompareExchange(&g_rjBusy, 1, 0) != 0) {
        std::string j = "{\"契约\":1,\"任务\":0,\"错误\":\"忙\",\"说明\":\"上一次解析还在跑，等它回话\"}";
        return RenameReply(buf, cap, j);
    }
    /* 组提示词: 常量 + 【本次请求】 */
    std::wstring prompt = kRenamePrompt;
    prompt += L"\n【本次请求】\n原句：";
    prompt += sentence;
    prompt += L"\n排队：";
    prompt += std::to_wstring(nFiles);
    prompt += L" 个文件，其中文件夹 ";
    prompt += std::to_wstring(nDirs);
    prompt += L" 个\n样本文件名：\n";
    for (auto& l : leaves) { prompt += l; prompt += L"\n"; }
    /* 请求体 (Responses API, 与 AgentCompactCall 同一端点口径) */
    picojson::object c1;
    c1["type"] = picojson::value("input_text");
    c1["text"] = JS(prompt);
    picojson::array ca;
    ca.push_back(picojson::value(c1));
    picojson::object item;
    item["role"] = picojson::value("user");
    item["content"] = picojson::value(ca);
    picojson::array input;
    input.push_back(picojson::value(item));
    picojson::object body;
    body["model"] = JS(p->model);
    body["input"] = picojson::value(input);
    body["max_output_tokens"] = JN(2048);
    body["stream"] = JB(true);
    picojson::object reasoning;
    reasoning["effort"] = picojson::value("none");
    body["reasoning"] = picojson::value(reasoning);
    /* 请求要素快照 (UI 线程取, worker 只读) */
    if (g_rj && InterlockedCompareExchange(&g_rj->done, 1, 1)) {   /* 上一单已跑完: 收尸体 */
        if (g_rj->th) { if (g_rj->th->joinable()) g_rj->th->join(); delete g_rj->th; g_rj->th = NULL; }
        delete g_rj;
        g_rj = NULL;
    }
    RenameJob* rj = new RenameJob();
    rj->task = ++g_rjTask;
    rj->t0 = GetTickCount64();
    rj->keyA = U8(p->apiKey);
    rj->body8 = picojson::value(body).serialize();
    std::wstring base = TrimW(p->baseUrl);
    while (!base.empty() && base.back() == L'/') base.pop_back();
    bool secure = true;
    if (base.rfind(L"https://", 0) == 0) { secure = true; base = base.substr(8); }
    else if (base.rfind(L"http://", 0) == 0) { secure = false; base = base.substr(7); }
    size_t slash = base.find(L'/');
    std::wstring hostpart = slash == std::wstring::npos ? base : base.substr(0, slash);
    std::wstring path = slash == std::wstring::npos ? L"" : base.substr(slash);
    rj->secure = secure;
    rj->port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    {
        std::wstring host = hostpart;
        size_t colon = host.rfind(L':');
        if (colon != std::wstring::npos) {
            int pt = _wtoi(host.substr(colon + 1).c_str());
            if (pt > 0) rj->port = (INTERNET_PORT)pt;
            host = host.substr(0, colon);
        }
        rj->hostA = U8(host);
    }
    rj->pathA = U8(path + L"/responses");
    g_rj = rj;
    rj->th = new std::thread(RenameWorker, rj);
    std::string j = "{\"契约\":1,\"任务\":" + std::to_string(rj->task) + "}";
    return RenameReply(buf, cap, j);
}
