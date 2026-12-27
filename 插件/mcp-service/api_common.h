/*
 * api_common.h — MCP 服务插件的内部接缝
 * ============================================================================
 * 一份"操作表"喂三个消费者 (表本体在 api_ops.cpp 的 kOps):
 *   ① REST 端点 (GET/POST /search、/select…) —— 脚本 curl 一行就能打
 *   ② GET /api 自描述目录 —— 每个操作的参数/示例/所需开关, 现场按表生成
 *   ③ MCP tools/list + tools/call —— 标准 Model Context Protocol, AI 客户端直接接
 * 三处只差名字与形态, **实现只有一份**: 新增一个操作 = 表里加一行 + 写一个 handler。
 *
 * 线程: HTTP 工作线程跑 handler; 碰界面/宿主 UI-only API 的一律经 UiPost 编组到宿主 UI 线程
 *       (作业队列在 mcp_service.cpp)。引擎直连 (xjs_db_* / xjs_result_*) 的读操作任意线程。
 * 边界: 本头只在插件内部, 不过宿主 ABI。
 */
#ifndef XJS_DATA_API_COMMON_H
#define XJS_DATA_API_COMMON_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX          /* gdiplus 与 windows.h 的 min/max 宏冲突 */
#define NOMINMAX
#endif
#include "xjs_mcp_platform.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include <functional>

#include "xjs_plugin_sdk.h"
#include "picojson.h"

#define XJS_MCP_VERSION "2.8.0"

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002   /* Win 8.1+; 旧 SDK 头缺此宏 */
#endif

/* ---- 进程内共享状态 (mcp_service.cpp 定义) ---- */
extern XjsPluginCtx*        g_ctx;
extern const XjsPluginHost* g_host;
extern struct xjs_engine*   g_engine;
extern std::string          g_token;      /* 访问令牌 (UTF-8, 空 = 不校验) */
extern int                  g_port;
extern bool                 g_opsAllow;   /* 配置「允许界面操作」(默认开) */
extern bool                 g_diskAllow;  /* 配置「允许改磁盘」(默认关) */
extern bool                 g_shotSaveAllow;  /* 配置「允许截图落盘」(默认关; 与改磁盘分开: 截的是画面不是用户文件) */
extern bool                 g_gifSaveAllow;   /* 配置「允许 GIF 录屏落盘」(默认关; 录像比单帧截图敏感, 与截图落盘是两道独立闸) */
extern int                  g_gifMaxSec;      /* 配置「最大录制秒数」(5~120, 默认 30; AI 忘了喊停时的自动天花板) */
extern bool                 g_confirmWrites;  /* 配置「危险动作要确认」(默认开: 删/改名/移动/打开可执行文件前弹宿主询问框) */
extern std::vector<std::wstring> g_opDirs;    /* 配置「允许操作的目录」(归一后的绝对路径 + 尾路径分隔符; 空 = 不限) */
extern int                  g_limitMax;   /* 配置「单次返回条数上限」 */

/* ---- 宿主扩展 API 指针 (ResolveHostApis 在 Init 里按名解析; NULL = 旧宿主没有) ---- */
extern XjsApiWindowSelect   g_fnSelect;
extern XjsApiClipboardFiles g_fnClipFiles;
extern XjsApiSettingsGet    g_fnSetGet;
extern XjsApiSettingsSet    g_fnSetSet;
extern XjsApiGlobalGet      g_fnGlobGet;
extern XjsApiGlobalSet      g_fnGlobSet;
extern XjsApiWindowsEnum    g_fnWinEnum;
extern XjsApiWindowState    g_fnWinState;
extern XjsApiWindowCmd      g_fnWinCmd;
extern XjsApiWindowCreate   g_fnWinCreate;
extern XjsApiWindowEnsure   g_fnWinEnsure;
extern XjsApiWindowMove     g_fnWinMove;
extern XjsApiModesList      g_fnModesList;
extern XjsApiModesAdd       g_fnModesAdd;
extern XjsApiModesRemove    g_fnModesRemove;
extern XjsApiModesApply     g_fnModesApply;
extern XjsApiPluginsList    g_fnPluginsList;
extern XjsApiPluginsState   g_fnPluginsState;
extern XjsApiMsgSend        g_fnMsgSend;
extern XjsApiMsgBroadcast   g_fnMsgBroadcast;
extern XjsApiSkinsList      g_fnSkinsList;
extern XjsApiLangsList      g_fnLangsList;
extern XjsApiWindowResult   g_fnWinResult;
extern XjsApiWindowSelection g_fnWinSel;
extern XjsApiHostedFolders  g_fnHostedFolders;
extern XjsApiHostedToggle   g_fnHostedToggle;
extern XjsApiHostedChain    g_fnHostedChain;
extern XjsApiUrlRun         g_fnUrlRun;
extern XjsApiWindowCapture  g_fnCapture;
extern XjsApiSidebarSet     g_fnSidebarSet;
extern XjsApiSearchChainSet g_fnChainSet;    /* 整链替换置入 (2026-11-08 二批; NULL = 宿主太旧) */
extern XjsApiSettingsWindow g_fnSetWin;      /* 设置窗 开/切页/关/查 */
extern XjsApiSettingsCapture g_fnSetCap;     /* 设置窗截帧 */
extern XjsApiWindowSnippet  g_fnWinSnippet;  /* 每窗内容片段表读取 */
extern XjsApiConfigGet      g_fnCfgGet;
extern XjsApiConfigSet      g_fnCfgSet;
extern XjsApiUiConfirm      g_fnConfirm;     /* 宿主询问框 (2026-11-08 三批; NULL = 宿主太旧) */
extern XjsApiAppQuit         g_fnAppQuit;     /* 正常退出 (2026-12-10; NULL = 宿主太旧) */
extern XjsApiAppSaveDatabase g_fnSaveDb;      /* 立即落盘 (2026-12-10) */
extern XjsApiAppRebuildIndex g_fnRebuild;     /* 重建索引 (2026-12-10) */
extern XjsApiAppProcessInfo  g_fnProcInfo;    /* 进程体检 (2026-12-10) */
extern XjsApiPluginsSetEnable g_fnPluginsSetEnable;  /* 插件启停 (2026-11-11; NULL = 宿主太旧) */
extern XjsApiPluginsConfig   g_fnPluginsCfg;         /* 跨插件读配置 */
extern XjsApiPluginsConfigSet g_fnPluginsCfgSet;     /* 跨插件写配置 */
extern XjsApiMarketWindow    g_fnMkWin;              /* 商城窗 开/关/查 */
extern XjsApiMarketCapture   g_fnMkCap;              /* 商城窗截帧 */
extern XjsApiWindowLayout    g_fnWinLayout;          /* 界面几何 (截图/录像打码用; 2026-11-12; NULL = 宿主太旧) */
extern XjsApiWindowInput     g_fnWinInput;           /* 搜索窗内部事件注入 (测试; 2026-11-30; NULL = 宿主太旧) */
extern XjsApiUiMenu          g_fnUiMenu;             /* 活动菜单结构化读取/操作 (2026-12-27; NULL = 宿主太旧) */
extern XjsApiUiVirtualMouse  g_fnVirtMouse;          /* 宿主通用虚拟鼠标 (2026-12-27; NULL = 宿主太旧) */
extern XjsApiPluginWindows   g_fnPluginWins;         /* 插件自建窗口清单 (2026-11-30; NULL = 宿主太旧) */
extern XjsApiPluginWindowCapture g_fnPluginWinCap;   /* 插件窗口截帧 → PNG */
extern XjsApiPluginWindowInput   g_fnPluginWinInput; /* 插件窗口内部事件注入 */
extern XjsApiPluginWindowOpen    g_fnPluginWinOpen;  /* 按插件标识触发开窗命令 */
extern XjsApiPluginWindowClose   g_fnPluginWinClose; /* 按 token 通用关窗 */
extern XjsApiUiPost          g_fnUiPost;             /* 非 Win32 平台的 UI 编组; NULL = 宿主太旧 */
void ResolveHostApis();

/* ---- 参数读取 ----
 * 一个操作的入参在三种来路下形状不同: MCP 给真 JSON 值, REST 的 query 恒字符串, POST 可给 JSON 体。
 * Args 把三者归一: 每个 getter 自己解释 (字符串 "5" 也是 5, "[1,2]" 文本也是数组)。
 * 键名两套都收, 但**对外主键是英文** (MCP 的 inputSchema 只列英文): 有些函数调用通道要求参数名匹配
 * ^[a-zA-Z_][a-zA-Z0-9_]*$, 中文键会被整包拒收; 模型也更容易把 q/limit/window 映射对。
 * 中文键仍是合法别名 —— 归一在 NormalizeKeys 一处做完, handler 里照旧读中文主键。 */
struct OpDef;   /* 操作表条目 (定义在下方); Args 的校验口要按 schema 白名单认键 */
struct Args {
    picojson::object o;
    bool Has(const char* key) const;
    bool Need(const char* key, std::string* err) const;   /* 必填缺失 = 假 + 点名缺哪个 */
    std::string Str(const char* key, const char* def = "") const;
    long long   Num(const char* key, long long def = 0) const;
    int         Int(const char* key, int def = 0) const;
    bool        Flag(const char* key, bool def = false) const;
    std::string Json(const char* key, const std::string& def = "") const;
    /* 取一组字符串/数字 (数组 或 逗号/分号/换行分隔的文本); 条目内的空格保留 (文件名里本来就有) */
    std::vector<std::string> Ids(const char* key) const;
    /* schema.properties 之外的键 = 参数名拼错; 拒绝并列出拼错的那些 (不许静默忽略) */
    bool OnlyKnown(const std::vector<std::string>& known, std::string* err) const;
};

/* 中文主键 + 英文别名的取值口: 两个键名任一命中都算 */
std::string ArgAnyStr(const Args& a, const char* cn, const char* en, const char* def = "");
long long   ArgAnyNum(const Args& a, const char* cn, const char* en, long long def);
bool        ArgAnyFlag(const Args& a, const char* cn, const char* en, bool def);
std::vector<std::string> ArgAnyIds(const Args& a, const char* cn, const char* en);
std::string ArgAnyJson(const Args& a, const char* cn, const char* en, const std::string& def = "");
/* 操作表里那份合法参数名清单 (校验拼错用; 中英文别名都在里面) */
std::vector<std::string> OpKeys(const OpDef* op);
/* 中文主键 → 对外英文主键 (别名表的第一个词); 没有别名 = 原样返回 */
std::string CanonEnKey(const char* cn);
/* 入参键名归一成中文主键: **按这条操作自己的 schema 认**, 不用全局反查表 ——
 * op/action/id/text/mode 这几个英文词在不同操作里指向不同中文键 (操作|增删|动作, 文件ID|标识…),
 * 全局反查必然串档。skipRouting=true 时放过 REST 的路由参数 (token/op/shot/shot_path),
 * 否则 /call?op=file_op 会被归一成 操作="file_op" 打进 handler。 */
picojson::object NormalizeKeys(const OpDef* op, const picojson::object& in, bool skipRouting);
/* 这条操作需要的宿主扩展 API 当前宿主没有 → 回点名文案 (空 = 齐) */
std::string MissingApiText(const OpDef* op, const Args& a);

/* ---- 操作表 ---- */
enum {
    OP_WRITE  = 1 << 0,   /* 有副作用: REST 必须 POST + 带 X-Action 头 (挡网页跨站) */
    OP_UI     = 1 << 1,   /* 需要编组到宿主 UI 线程 (碰窗口/界面/设置) */
    OP_OPS    = 1 << 2,   /* 需要「允许界面操作」开 (默认开) */
    OP_DANGER = 1 << 3,   /* 需要「允许改磁盘」开 (默认关) */
    OP_MODAL  = 1 << 4    /* 可能弹框等用户: UI 线程等待上限放宽 */
};

/* handler 跑在 HTTP 工作线程: 回 HTTP 状态码 (200/400/403/500/503), out = JSON 值原文, err = 失败原因 */
typedef int (*OpFn)(const Args& a, std::string* out, std::string* err);

struct OpDef {
    const char* name;     /* 操作名 = MCP 工具名 = /call?op= 的值 (ASCII) */
    const char* path;     /* REST 路径 */
    const char* title;    /* 中文短名 */
    const char* group;    /* 分组标题 (MCP tools/list 的 _meta.分组; 全部工具靠它归类, 不删工具) */
    const char* desc;     /* 给 AI/人看: 干什么 + 什么时候用 + 关键约束 */
    const char* schema;   /* JSON Schema 原文 (MCP inputSchema / 目录里的参数表) */
    const char* example;  /* 跟在端点后面的查询串示例 (演示 + 目录可读) */
    int   flags;
    OpFn  fn;
    /* 返回结构 (MCP tools/list 的 outputSchema, 与 structuredContent 成对)。
       NULL = 不声明 —— 宁可不声明, 也不给一张 {"type":"object"} 空壳骗客户端去校验。
       字段一律用**英文键** (与 MCP 回包经 McpEnglishKeys 折算后的形状一致)。
       放在末尾: 表里没写这一项的条目自动零初始化, 不必逐行补。 */
    const char* outputSchema = nullptr;
};
extern const OpDef kOps[];
extern const int   kOpsCount;
const OpDef* FindOp(const char* name);
/* 按 REST 路径找操作。同一句路径可以挂两条 (读 = GET / 写 = POST):
   /settings = get_settings + set_settings, /clipboard = 读 + 写文字, /modes = 列 + 增删用 ——
   必须按"这次是不是写"选, 否则 POST 会打到读的那一条上, 用户以为改了其实没改。 */
const OpDef* FindOpByPath(const char* path, bool wantWrite);
/* 跑一个操作: 先过 RunOp 里那两道闸 (界面操作/改磁盘) 与"宿主 API 存在性", 再进 handler;
   截图落盘 / GIF 录屏落盘 / 危险动作确认三道闸由各自的 handler 点名查 (它们挂在具体动作上,
   不是整类写操作)。五道闸的当前值统一由 GatesJson 给, 拒绝要说出缺哪条开关、去哪开。
   REST 与 MCP 都走这一条, 参数校验与闸门只有一份。 */
int RunOp(const OpDef* op, const Args& a, std::string* out, std::string* err);
void OpsCleanup();        /* 释放私有结果对象 (Shutdown/OnDisabled/OnHostGone) */

/* ---- UI 线程编组 (实现 = mcp_service.cpp 的 message-only 窗作业队列) ----
 * fn 在宿主 UI 线程执行, 回 0 = 成功并把结果 JSON 写进 *out; 非 0 = 宿主错误码, 原因写 *err。
 * 超时 = 回假并把作业标撤销 (UI 线程走到时会跳过它, 可能正卡在弹框里)。 */
bool UiPost(const char* what, std::function<int(std::string* out, std::string* err)> fn,
            DWORD timeoutMs, std::string* out, std::string* err);
DWORD UiTimeoutFor(int opFlags);

/* ---- 查询取消 (实现 = api_ops.cpp) ----
 * 本服务没有推送通道 (GET /mcp = 405), 所以 progress 发不出去; 但 notifications/cancelled 是
 * 客户端**发过来**的, 收得住。一条 tools/call 在跑长查询时客户端超时撤销, 不真取消的话引擎那条
 * 查询还在跑 (下一次调用还得排队等它)。做法: 调用开始登记 requestId → 本线程的取消标志,
 * RunQuery 的轮询每圈看一眼, 置位就 CancelSearch 并如实回报。 */
void QueryCancelBegin(const std::string& idJson, std::atomic<bool>* flag);
void QueryCancelEnd(const std::string& idJson);
void QueryCancelMark(const std::string& idJson);   /* 收到 notifications/cancelled: 置位 (查不到 = 那条已结束) */

/* ---- 危险动作的两道插件侧闸 (实现 = api_ops.cpp) ---- */
/* 路径归一 (绝对化 + 去 ..): 白名单与询问框文案都用归一后的路径, 别拿原始串比 */
std::wstring NormalizePath(const std::wstring& p);
/* 这条路径落在「允许操作的目录」里吗 (清单空 = 不限); 不在 = 假 + 点名是哪条路径与清单 */
bool PathInScope(const std::wstring& full, std::string* err);
/* 可执行/可脚本类扩展名 (打开它 = 可能直接跑代码): 命中即拦一道 */
bool IsExecExt(const std::wstring& path);
/* 弹宿主询问框要用户点头。回 200 = 放行; 403 = 用户取消/宿主没有这个口; 503 = 等 UI 线程超时。
   「危险动作要确认」关着 = 直接 200 (调用方自己决定还要不要拦, 例如可执行扩展名是黑名单硬拒)。 */
int ConfirmDanger(XjsWindowToken windowToken, const std::string& title, const std::string& desc, std::string* err);

/* ---- 宿主"调用方缓冲"约定的两步取回 (buf=NULL 报所需字节数 → 再取全) ---- */
int HostBufCall(const std::function<int(char* buf, int cap)>& call, std::string* out);
const char* HostErrText(int code);

/* ---- 小工具 (mcp_service.cpp 定义) ---- */
std::string JEsc(const std::string& utf8);
std::string JStr(const std::string& utf8);
std::string B64Encode(const char* d, size_t n);
std::string W2Utf8(const std::wstring& w);
std::wstring Utf8ToW(const std::string& s);
std::string MsToTimeText(long long ms);         /* Unix 毫秒 (引擎时间 API 的尺度) → "YYYY-MM-DD HH:MM:SS" (本地) */
long long   MsToEpochSec(long long ms);         /* Unix 毫秒 → Unix 秒 (模型算"几天前"用得上) */
std::string UrlDecode(const std::string& s);
void        DlLog(int level, const std::string& utf8);
std::string EngineLastMsg();

/* ---- 截图 (mcp_service.cpp): 宿主 window.capture 优先 (UI 线程编组, 托盘也能出图), 旧宿主降级直抓 ----
 * targetKind: 0 = 搜索窗 (按 windowToken), 1 = 设置窗单例, 2 = 商城窗单例 (都要先开窗) */
bool GrabWindowPng(XjsWindowToken windowToken, int targetKind, std::string* png, int* w, int* h, std::string* err);
/* 后台抓帧 (截图降级直抓 与 GIF 录制共用同一条路径, 实现在 mcp_service.cpp):
   PrintWindow(PW_RENDERFULLCONTENT) 把整扇窗画进 32bpp top-down DIB, 返回 BGRA 像素
   (alpha 强制 255, 全帧不透明)。**不激活窗口、不抢前台焦点、不临时亮窗、不向窗口线程发消息**,
   跨线程安全, 因此录制线程可以自己按帧率节拍抓, 不必编组到 UI 线程。 */
bool GrabWindowBgra(HWND hw, std::vector<uint8_t>* bgra, int* w, int* h, std::string* err);
/* shot=1/shot=file 的两种方式追加进一个 JSON 对象文本 (在收尾 } 之前 splice);
   allowFileSaveHeader = 请求带了 X-File-Save 头 (file 模式的跨站闸门) */
void AppendShotJson(const Args& a, std::string* objJson, std::string* err, bool allowFileSaveHeader);

/* GDI+ 生命周期 (mcp_service.cpp): 首次用到时起一次, 与进程同寿 —— 截图降级编码与打码共用 */
bool GdiplusEnsure();

/* ---- MCP (api_mcp.cpp) ----
 * McpHandle: 一条 JSON-RPC 请求 → 一条响应 (或 202 空体 = 通知)。
 * 同时吃 2024-11-05..2025-11-25 的 initialize 握手与 2026-07-28 的无状态 server/discover。 */
void McpHandle(const std::string& body, const std::string& protoHeader, std::string* resp,
               int* httpStatus, std::string* contentType);
std::string McpApiDocMarkdown();     /* GET /api?format=md 与 MCP 资源 doc://api 同一份生成 */
std::string McpSyntaxDoc();          /* 检索语法 + 当下可用字段/分类 (现采) */
/* 长文档按 "## " 小节切: section 为空 = 全文; "toc" = 小节目录; 1 起数字 = 第 N 节;
   其余 = 小节标题的精确/子串匹配 (大小写不敏感)。找不到 = 空串 + err 列出可用小节。
   MCP resources/read 的 ?section= 与 REST GET /doc 的 &section= 共用这一份, 不写第二套切片逻辑。 */
std::string McpDocSection(const std::string& full, const std::string& section, std::string* err);

#endif /* XJS_DATA_API_COMMON_H */
