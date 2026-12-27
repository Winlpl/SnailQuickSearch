#ifndef XJS_PLUGIN_SDK_H
#define XJS_PLUGIN_SDK_H
/* ============================================================================
 * xjs_plugin_sdk.h — SnailQuickSearch 原生插件 SDK (纯 C ABI, v4)
 * ============================================================================
 * 插件作者只需要本头文件 (+ 可选的 xunjieso\ 下 xunjieso.h / xunjieso.lib 直连搜索引擎)。
 * v2 变更: 订阅事件不再携带 JSON 数据载荷 (曾把全选打成几百 MB paths JSON = 卡顿源),
 *   OnEvent 只传 (事件类型, 窗口令牌, 结果对象), 数据一律直连引擎自取; 宿主表删除
 *   SelectionJson (同理, 插件自取选中集)。
 * v3 变更: 命令/动态菜单/预览接管/搜索模式/输入拦截回调全部 C 化, 文件上下文传
 *   引擎 FileId 数组 (不再传 paths JSON), 预览只传 fileId (路径/名称/扩展名经
 *   xjs_db_GetPath/GetName 自取); 宿主表 OpenPath → OpenFile (按 fileId 打开)。
 * v4 变更: 新增"面板接管"能力 (清单 能力:"preview-panel") — 插件整体接管预览面板内容区,
 *   宿主转发 鼠标/滚轮/键盘/IME (XjsPlugin_OnPanelEvent), 插件交付整块位图 (PanelDeliver
 *   Bitmap)。原 preview 能力只交付静态位图/文本, 撑不起可交互 UI (AI 助手等聊天面板)。
 *   宿主表按"只追加"纪律扩了 6 个 Panel* 指针, 插件取用前先校验 host->size。
 * v4 表尾追加 (2026-09-24 起, 宿主表冻结): 设置读写/界面操作/搜索模式/侧栏推送/搜索范围等
 *   一律经 QueryApi(name) 解析 (见下方名称常量), 不再扩 XjsPluginHost 结构、不动 ABI 号。
 *   2026-10-26 追加 "sidebar.set" (侧栏分组模型) / "hosted.folders" (以一组目录为搜索范围),
 *   并给 BuildMenu 加 kind="sidebar" (侧栏项右键菜单, 见下方导出面注释)。
 *   2026-10-27 追加 "hosted.toggle"/"hosted.chain"/"ui.input", 侧栏项图标两路 (图标路径/图标文件),
 *   并给 BuildMenu 加 kind="tag" (胶囊右键菜单, 能力 "tagMenu") —— 全部是"加名字/加 kind 值",
 *   本结构与 ABI 号一处未动。
 *   2026-10-28 追加可选导出 XjsPlugin_OnDrop (把文件/文件夹拖到侧栏分组上), 见导出面节 ——
 *   GetProcAddress 探测, 同样不动本结构与 ABI 号。
 *   2026-10-28 追加可选导出 XjsPlugin_OnOpenRequest: **"打开"动作在执行前先问插件**, 首个返回非 0
 *   的插件即接管这次打开 (宿主不再打开) —— 锁定外部文件对话框的插件用它把"打开"改成"交给对话框"。
 *   2026-10-28 追加 "window.ensure" (按名取持久窗口: 存活窗复用 → 未打开档案按槽重建 → 都没有
 *   才新建并命名) —— 与 URL `win=` 走同一实现; 同样只加名字, 不动结构与 ABI 号。
 *   2026-10-28 追加 "window.move" (按屏幕像素摆窗, 停靠到外部窗口下面用)。
 *   2026-10-28 **撤销** "filedlg.get" 与事件位 XJS_PLUGIN_EVT_FILEDLG: 认一个窗"是不是别人的
 *   打开/保存对话框"是**具体插件自己的活**, 宿主不该替插件判断, 也不该把认法做成一条公共 API
 *   发给所有插件 (用户口径: "这个判断就不应该由宿主程序来判断啊, 也不应该给插件提供这个功能,
 *   应该由用户自己插件去实现")。需要它的插件 (file-dialog) 自己挂 win-event 钩子自己认,
 *   认法与实锤口径记在插件源码里 (fd_watch.cpp)。
 *   2026-10-28 表尾追加 "url.run" (+ 能力位 "urlCommand"): 插件执行一条 `snailsearch://` 命令,
 *   与外部投递共用同一份解析/应用实现 —— "URL 协议能改的一切"插件都能改, 不必注册协议、不走命令行。
 *   2026-11-08 表尾追加 "window.capture" (某窗当前帧 PNG) / "window.select" / "clipboard.files":
 *   选中集此前**只能读** (window.selection), 外部驱动界面无从下手 —— window.select 把"用户点那一行"
 *   的落点开给插件 (选中/滚动/焦点行/展开组行, 收尾同一次预览刷新), clipboard.files 补 Ctrl+C/Ctrl+X
 *   的 CF_HDROP; window.cmd 顺手补 refresh/back/forward (F5 与 Alt+←→ 的同一实现)。全部只加名字。
 *   2026-11-08 二批表尾追加 "search.chainSet" (整链**替换**置入: 先摘光旧胶囊再落词, 外部驱动的
 *   默认语义 —— SearchSetText 是"往框里打字", 旧胶囊存活, 两次不同条件会 AND 成恒空, 2026-11-08
 *   MCP 实测实锤) / "settings.window" + "settings.capture" (设置窗的开/切页/关/查与截帧 —— 此前
 *   插件够不到这扇窗) / "window.snippet" (把宿主按文件ID记的内容片段表读给插件; 引擎回调不留存)。
 *   2026-11-08 三批表尾追加 "ui.confirm" (弹宿主询问框并同步拿到点了哪个按钮): 插件要执行不可逆动作
 *   (删/改名/移动/打开可执行文件) 前自己拦一道 —— 与 ui.input 同族, 复用同一个自绘卡片与模态泵。
 *   2026-11-09 表尾追加 "nl.sentence": 把 `@一句话:` 拆句器公开给插件 (胶囊 + 多重搜索 JSON +
 *   错误信息一次给全)。**首条任意线程可调的解析型 API** —— 它是纯本地规则、不碰窗口状态,
 *   所以别套其余 API 的 UI 线程闸。同样只加名字, 结构与 ABI 号一处未动。
 *   2026-12-26 表尾追加 "result.dirTree" (当前结果集目录层级树全量聚合, 任意线程; 同一实现经
 *   插件/公共/xjs_result_tree.h 对原生插件开放, Lua 图表 files.tree() 也走同一宿主 API,
 *   避免通用结果聚合能力只服务某个插件/只给脚本)。同样只加名字, 结构与 ABI 号一处未动。
 *   2026-12-27 表尾追加 "result.dirChildren" (把目录树里折叠的 "其余" 展开为真实直属子项列表,
 *   分页/按占用排序; 同样任意线程、所有原生插件与 Lua files.dirChildren() 共用)。
 *   2026-12-27 表尾追加 "data.version" / "data.changesSince" (宿主统一数据变更中心游标:
 *   引擎同步/宿主改名删除/重建清库统一 revision+epoch; 插件收到 XJS_PLUGIN_EVT_SYNC 纯信号后
 *   按游标拉取变化详情，日志溢出或跳号自动 full=true; 任意线程可调; 所有原生插件与 Lua
 *   files.version/changesSince 共用)。
 *
 * 形态 = 清单 + DLL 双件:
 *   plugins\<插件id>\manifest.json   声明 (能力/菜单/搜索模式…)
 *     - 可选「分类图标」:[{"标识","名称","文件"}] —— 给 设置-分类与别名 的图标选择器提供插件图标;
 *       文件相对插件目录(越界/不存在整项忽略)。用户选中后 Filter.json 只存稳定主键
 *       插件:<插件id>/<标识>, 不存绝对路径; 插件搬目录/升级不影响已选分类。
 *   plugins\<插件id>\<名称>.dll      代码 (manifest "动态库" 字段指名; 可缺省 = 纯声明式插件)
 *
 * 硬契约 (违反必崩必返工):
 *   1. 边界上只传 C 类型与不透明句柄; 禁 STL/类/虚表/宽字符跨边界。
 *   2. 字符串一律 UTF-8、NUL 结尾; 长度参数 int(字节), 大整数 long long。
 *   3. 输出 = 调用方缓冲: int Fn(..., char* buf, int cap) — buf==NULL 或 cap==0 时
 *      返回"所需字节数"(不含 NUL), 否则返回实际写入字节数; 负值 = 错误码。
 *      宿主不分配任何需要插件释放的内存, 插件同样不得要求宿主释放。
 *   4. 结构体只追加字段: 插件先校验 host->size 够不够自己要用的最后一个指针再调
 *      (旧宿主跑新插件 = 干净失败, 不崩)。
 *   5. 异常禁止越过边界 (双方都不做 try); 崩溃由宿主 VEH 取证设施记录 (模块+偏移)。
 *   6. 插件是外部输入: 返回给宿主的长度/JSON/路径都会被校验, 越界即拒绝。
 *
 * 线程契约 (错线程调用返回 XJS_PLUGIN_ERR_THREAD, 不排队不阻塞不崩):
 *   - 宿主→插件回调: 只在 UI 线程、绝不在 WM_PAINT 内; 重活请自开线程 (Shutdown 里 join)。
 *   - 插件→宿主: 文件/存储/Log/Subscribe 任意线程; 界面/对话框/Toast/GetSkinJson 仅 UI 线程。
 *   - 插件自建窗口 (type:"app") 的生命周期完全自理, 宿主不代管。
 *
 * 直连搜索引擎 (本 SDK 特有口径, 比经宿主封装更灵活):
 *   include "xunjieso.h" 并把 xunjieso\ 加入 include 路径、链接 xunjieso\xunjieso.lib — 宿主进程已加载 xunjieso.dll,
 *   加载器按模块名绑定到同一实例; xjs_GetDefaultEngine() 即取引擎句柄。
 *   注意: 结果对象要在引擎空闲态创建 (xjs_db_GetEngineState()==0), 库未就绪时创建的
 *   结果对象会被永久定成文件名序。
 *   没有沙箱 (诚实口径, 2026-10-27 删「权限」声明字段): 原生插件与主程序同地址空间同权限,
 *   声明闸防不住绕道的 DLL; 真正防线 = 新插件默认禁用 + 用户知情 + 只装可信来源。
 * ============================================================================ */

#define XJS_PLUGIN_ABI_VERSION 4

/* x64 下调用约定为空 (与 xunjieso.h 的 XJS_CALL 同口径) */
#define XJS_PLUGIN_CALL

/* 跨平台导出：Windows 走 dllexport；Linux/macOS 用默认可见性（-fvisibility=hidden 时也能导出）。 */
#if defined(_WIN32)
#define XJS_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define XJS_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define XJS_PLUGIN_EXPORT
#endif

typedef struct XjsPluginCtx XjsPluginCtx;      /* 宿主创建的插件身份 (所有回调/API 首参, 原样回传) */
typedef unsigned long long XjsWindowToken;     /* 不透明窗口令牌 (只在宿主回调参数里产生, 原样回传;
                                                  0 = 主窗缺省); 插件不得缓存/伪造, 失效 = ERR_NOTFOUND */

/* 错误码 (所有 API 通用; 返回"长度"的 API 以负值为错) */
enum {
    XJS_PLUGIN_OK = 0,
    XJS_PLUGIN_ERR_ARG = -1,        /* 参数非法 (路径/键名/JSON 越界) */
    XJS_PLUGIN_ERR_PERM = -2,      /* 插件被禁用 (宿主闸门) 或未声明所需能力位 */
    XJS_PLUGIN_ERR_THREAD = -3,     /* 错线程调用 (仅 UI 线程的 API) */
    XJS_PLUGIN_ERR_STATE = -4,      /* 状态不允许 (如引擎忙) */
    XJS_PLUGIN_ERR_NOTFOUND = -5,   /* 目标不存在 (路径/窗口令牌失效) */
    XJS_PLUGIN_ERR_IO = -6,         /* 文件读写失败 */
    XJS_PLUGIN_ERR_OVERFLOW = -7,   /* 输出缓冲不够 (返回所需长度) */
    XJS_PLUGIN_ERR_FAIL = -8        /* 其它失败 */
};

/* 事件掩码 (Subscribe; 事件 = 纯信号, 只带 (事件类型, 窗口令牌, 结果对象), 不打包任何数据 —
   搜索结果对象就是引擎对象, 选中集/结果集/路径一律经 xunjieso.h 直连自取) */
enum {
    XJS_PLUGIN_EVT_SEARCH_COMPLETE = 1 << 0,   /* 搜索完成 (window/result = 所属窗口; count 自取 xjs_result_GetCount) */
    XJS_PLUGIN_EVT_SELECTION       = 1 << 1,   /* 选中变化 (window/result = 所属窗口; 选中自取 GetSelectedCount/CopySelectedFileId) */
    XJS_PLUGIN_EVT_SYNC            = 1 << 2,   /* 数据变化 settled 纯信号 (进程级: window=0, result=NULL; 变化详情用 data.version/data.changesSince 拉取) */
    XJS_PLUGIN_EVT_DBSTATE         = 1 << 3,   /* 库状态 (预留; 进程级: window=0, result=NULL) */
    XJS_PLUGIN_EVT_SKIN           = 1 << 4,  /* 皮肤变化 (window = 换肤窗口令牌; 自建窗口取新皮肤重绘, 配合 GetSkinJsonOf) */
    XJS_PLUGIN_EVT_PLUGINS        = 1 << 5  /* 插件启停/注册表变化 (进程级: window=0, result=NULL;
                                                2026-09-24; 有同伴上线/下线/重扫后派发, 收到后重查
                                                plugins.list; 启动期不派发 — Init 时自行查一次) */
    /* 1 << 6 曾是 XJS_PLUGIN_EVT_FILEDLG (外部文件对话框)。已撤销: 认窗口是具体插件自己的活,
       宿主不再替插件判断也不派发这类事件 (2026-10-28 用户口径, 见文件头注)。
       这个位不要复用 —— 旧插件二进制里可能还留着它的订阅掩码。 */
};

/* Toast 类型 */
enum { XJS_PLUGIN_TOAST_INFO = 0, XJS_PLUGIN_TOAST_SUCCESS = 1, XJS_PLUGIN_TOAST_WARN = 2, XJS_PLUGIN_TOAST_ERROR = 3 };

/* 面板接管事件类型 (OnPanelEvent 的 ev->type; 全部 UI 线程) */
enum {
    XJS_PANEL_OPEN = 1,         /* 会话开启 (serial/w/h/scale 有效; 渲染首帧并交付) */
    XJS_PANEL_CLOSE = 2,        /* 会话结束 (预览头 ✕ / 窗口销毁 / 宿主强制; 收尾自绘状态与线程) */
    XJS_PANEL_RESIZE = 3,       /* 面板像素尺寸变化 (serial 已递增; 按新 w/h/scale 重排重交付) */
    XJS_PANEL_MOUSE_MOVE = 4,   /* x/y = 面板内容区内像素坐标 (按下拖拽中面板外也持续转发; x=y=-1 = 指针已离开面板, 悬停态应复位) */
    XJS_PANEL_LDOWN = 5,  XJS_PANEL_LUP = 6,  XJS_PANEL_RDOWN = 7, XJS_PANEL_RUP = 8,
    XJS_PANEL_DBLCLK = 9,
    XJS_PANEL_WHEEL = 10,       /* delta = 滚轮增量 (正值向上, WHEEL_DELTA 整数倍) */
    XJS_PANEL_KEY_DOWN = 11,    /* delta = 虚拟键码 (仅插件 PanelSetFocus(1) 期间投递) */
    XJS_PANEL_KEY_CHAR = 12,    /* ch = UTF-32 码点 (键盘字符与 IME 上屏均拆码点投递) */
    XJS_PANEL_FOCUS = 13,       /* delta = 1 宿主窗口激活 / 0 失活 (熄自绘光标用) */
    XJS_PANEL_CAPTURE_LOST = 14,/* 鼠标捕获被系统夺走 (拖拽态应复位) */
    XJS_PANEL_KEY_BLUR = 15     /* 宿主收回键盘让渡 (用户点击了面板内容区以外的宿主 UI):
                                   输入框/对话框字段应失焦熄光标; 键盘此后不再投递 KEY_* */
};

/* 面板事件载荷 (纯 C 值; x/y 坐标 = 面板内容区左上为原点的物理像素) */
typedef struct XjsPanelEvent {
    unsigned int structSize;   /* = sizeof(XjsPanelEvent) */
    int          type;         /* XJS_PANEL_* */
    long long    serial;       /* 面板世代 (OPEN/RESIZE 递增; 交付按它对齐) */
    int          w, h;         /* OPEN/RESIZE: 内容区像素尺寸 */
    float        scale;        /* OPEN/RESIZE: dpi×页面缩放 (96dpi=1.0); 字号/几何按它缩放 */
    int          x, y;         /* 鼠标: 面板内容区内像素坐标 */
    int          delta;        /* WHEEL: 滚轮增量; KEY_DOWN: 虚拟键码; FOCUS: 1/0 */
    unsigned int flags;        /* 修饰键: 1=Ctrl 2=Shift 4=Alt */
    unsigned int ch;           /* KEY_CHAR: UTF-32 码点 */
} XjsPanelEvent;

/* 命令/动态菜单的文件上下文类别 (OnCommand/BuildMenu 的 kind 参数) */
enum {
    XJS_PLUGIN_CTX_NONE  = 0,   /* 无文件上下文 (状态栏项/搜索框命令) */
    XJS_PLUGIN_CTX_FILE  = 1,
    XJS_PLUGIN_CTX_DIR   = 2,
    XJS_PLUGIN_CTX_DRIVE = 3
};

/* 插件信息 (GetInfo 返回; 指针必须指向插件内静态存储, 宿主只读不释放) */
typedef struct XjsPluginInfo {
    unsigned int abiVersion;   /* 插件编译时的 XJS_PLUGIN_ABI_VERSION, 必须 <= 宿主支持上限 */
    unsigned int structSize;   /* = sizeof(XjsPluginInfo) */
    const char*  id;           /* UTF-8; 必须与目录名/manifest "标识" 一致 (宿主交叉校验, 不一致拒载) */
    const char*  version;
} XjsPluginInfo;

/* 宿主 API 函数表 (Init 传入; 指针终身有效) */
struct XjsPluginHost {
    unsigned int abiVersion;   /* = XJS_PLUGIN_ABI_VERSION */
    unsigned int size;         /* = sizeof(XjsPluginHost); 插件先校验再取用后面的指针 */

    /* ---- 文件 (任意线程) ---- */
    /* 路径信息: {"exists":true,"dir":false,"size":123,"mtime":..,"ctime":..,"atime":..,"attrs":33} */
    int (XJS_PLUGIN_CALL *PathInfoJson)(XjsPluginCtx*, const char* path, char* buf, int cap);              /* file.read */
    /* 分块读: 返回实际读到的字节数; *eof=1 表示到文件尾; offset<0 = 从当前位置语义不支持, 一律绝对偏移 */
    int (XJS_PLUGIN_CALL *ReadFile)(XjsPluginCtx*, const char* path, long long offset, int len,
                                    char* buf, int cap, int* eof);                                          /* file.read */
    int (XJS_PLUGIN_CALL *WriteFile)(XjsPluginCtx*, const char* path, const void* data, int len);           /* file.write */
    /* 列目录: [{"name":"a.txt","dir":false,"size":1}] (不含 "." "..") */
    int (XJS_PLUGIN_CALL *ListDirJson)(XjsPluginCtx*, const char* path, char* buf, int cap);                /* file.read */
    /* pathsJson = ["..",".."] → 删除到回收站; 返回 JSON {"ok":n,"fail":n} */
    int (XJS_PLUGIN_CALL *DeleteToRecycle)(XjsPluginCtx*, const char* pathsJson, char* buf, int cap);       /* file.write */
    /* copy 非 0 = 复制否则移动; 返回 {"ok":n,"fail":n} */
    int (XJS_PLUGIN_CALL *MoveCopyJson)(XjsPluginCtx*, const char* pathsJson, const char* destDir,
                                        int copy, char* buf, int cap);                                       /* file.write */
    /* 改名/移动到 newPath (同盘改名或跨路径移动); newPath 已存在 = ERR_NOTFOUND 不覆盖 */
    int (XJS_PLUGIN_CALL *RenameTo)(XjsPluginCtx*, const char* path, const char* newPath, char* buf, int cap); /* file.write */

    /* ---- 系统 (任意线程) ---- */
    /* 直接 CreateProcessW 执行 (不走 cmd.exe, 防注入); argsJson = ["arg1","arg2"] (逐参传递);
       cwd 可 NULL; timeoutMs <=0 = 无限等 (UI 线程调用强制 30s 上限 — 同步 Wait 锁死整个
       程序, 重活一律自开线程)。返回 {"exitCode":n,"stdout":"..","stderr":"..","timedOut":bool}
       stdout/stderr 上限 4MB, 超出截断并附 "truncated":true */
    int (XJS_PLUGIN_CALL *ExecJson)(XjsPluginCtx*, const char* exe, const char* argsJson,
                                    const char* cwd, int timeoutMs, char* buf, int cap);                     /* exec */
    int (XJS_PLUGIN_CALL *ClipboardGetText)(XjsPluginCtx*, char* buf, int cap);                              /* file.read */
    int (XJS_PLUGIN_CALL *ClipboardSetText)(XjsPluginCtx*, const char* utf8);                                /* file.write */
    /* 文件/目录选择对话框 (仅 UI 线程): kind = "file"|"files"|"folder"|"save";
       optsJson = {"title":"..","filter":[["标签","*.png;*.jpg"],…],"initialDir":"..","initialName":".."}
       返回 {"paths":[…]} / {"path":".."} (save) / {} = 取消 */
    int (XJS_PLUGIN_CALL *DialogJson)(XjsPluginCtx*, const char* kind, const char* optsJson, char* buf, int cap);

    /* ---- 界面 (仅 UI 线程) ---- */
    /* 置入搜索词并触发搜索; kw=NULL 保持现词; execute=0 只填不搜;
       mode = "wildcard|regex|sql|lua" 切换该窗口搜索模式 (与 settings.set "搜索模式" 同口径:
       非法名 = ERR_ARG; 写入即落盘, 配合 execute=0 时模式在下次搜索生效); window=0 = 主窗 */
    int (XJS_PLUGIN_CALL *SearchSetText)(XjsPluginCtx*, XjsWindowToken window,
                                         const char* kwUtf8, const char* modeUtf8, int execute);              /* ui */
    /* 打开索引文件 (走宿主打开行为: 提权/异步/打开后隐藏) ; reveal 非 0 = 资源管理器定位;
       fileId = 引擎文件ID (路径宿主经 xjs_db_GetPath 自取; 非索引路径走插件自建进程执行) */
    int (XJS_PLUGIN_CALL *OpenFile)(XjsPluginCtx*, XjsWindowToken window, int fileId, int reveal);  /* ui */
    int (XJS_PLUGIN_CALL *ShowMainWindow)(XjsPluginCtx*);                                                     /* ui */
    /* 右下角 Toast 通知 (免费, 照正式版 notify 口径) */
    int (XJS_PLUGIN_CALL *Toast)(XjsPluginCtx*, XjsWindowToken window, const char* utf8, int type);
    /* 唤起本进程的顶层窗口到前台 (宿主"借前台线程"实现, 插件自建窗口启动后用它上前台;
       只收本进程窗口, 跨进程句柄 = ERR_NOTFOUND) */
    int (XJS_PLUGIN_CALL *Summon)(XjsPluginCtx*, void* hwnd);
    /* 皮肤/尺度 (仅 UI 线程): {"dpi":120,"zoom":1.25,"font":"Microsoft YaHei UI",
       "bg1":"#14171f","bg2":"#1b2030","panel":"#…","text":"#…","dim":"#…","accent":"#…","line":"#…",
       "panel2":…, "border":…, "borderStrong":…, "textDim":…, "textFaint":…, "snippet":…,
       "accent2":…, "accentSoft":…, "ok":…, "okSoft":…, "err":…, "errSoft":…, "warn":…,
       "rowHover":…, "hl":…, "hlBg":…, "timeBadge":…, "menuBg":…, "driveTrack":…, "zebra":…}
       供插件自建窗口画同风格 UI; 旧七键 (bg1/bg2/panel/text/dim/accent/line) 始终最先输出保持兼容,
       新增键与 list.paint 语义色槽同名同源。颜色为 #RRGGBB; 皮肤中带透明度的语义底
       (如 accentSoft/hlBg/menuBg/driveTrack/zebra) 输出 #AARRGGBB */
    int (XJS_PLUGIN_CALL *GetSkinJson)(XjsPluginCtx*, char* buf, int cap);
    /* 预览接管异步交付 (P2 preview 能力; requestId 必须来自 OnPreview 的 reqJson, 过期请求宿主静默丢弃)
       位图 = 32bpp BGRA 自上而下, stride 为字节行距 */
    int (XJS_PLUGIN_CALL *PreviewDeliverBitmap)(XjsPluginCtx*, int requestId, int w, int h,
                                                const void* bgra, int stride);
    int (XJS_PLUGIN_CALL *PreviewDeliverText)(XjsPluginCtx*, int requestId, const char* utf8);

    /* ---- 事件订阅 (任意线程调 Subscribe, 交付恒在 UI 线程; 掩码见 XJS_PLUGIN_EVT_*) ---- */
    int (XJS_PLUGIN_CALL *Subscribe)(XjsPluginCtx*, unsigned int mask);

    /* ---- 插件私有存储 (任意线程; 一文件一键, 落 plugins\<id>\data\<key>;
            键 = UTF-8 任意文字 (建议中文主键, 与配置文件口径一致), 禁控制字符与 \/:*?"<>|, ≤128 字节;
            值为任意字节 (约定 UTF-8)) ----
       StorageGet 两步读: buf=NULL 返回所需字节数; 再按该数请求 = 恰好取全 (返回值=实际写入数;
       需安全 C 串自留 1 字节缓冲) */
    int (XJS_PLUGIN_CALL *StorageGet)(XjsPluginCtx*, const char* key, char* buf, int cap);
    int (XJS_PLUGIN_CALL *StorageSet)(XjsPluginCtx*, const char* key, const char* data, int len);
    int (XJS_PLUGIN_CALL *StorageRemove)(XjsPluginCtx*, const char* key);

    /* ---- 调试 (任意线程; 只进调试器 OutputDebugString, 不落盘) ----
       无调试器时宿主不调用 OutputDebugString (IsDebuggerPresent 闸) — 它无接管会以
       DBG_PRINTEXCEPTION_C 走一轮异常派发, 被监控采集点记成异常事件 */
    void (XJS_PLUGIN_CALL *Log)(XjsPluginCtx*, int level /*0 debug 1 info 2 warn 3 error*/, const char* utf8);

    /* ---- 面板接管 (v4 追加; 声明 能力:"preview-panel" 且实现 OnPanelEvent 才有效) ----
       插件整块接管预览面板体 (含头部带, 宿主不画头部; 关闭按钮 = 插件自绘 ✕, 点击调
       PanelClose 结束接管并恢复接管前预览)。
       交互模型: 宿主转发鼠标/滚轮/键盘/IME (OnPanelEvent), 插件渲染整块位图交付; 渲染前先
       PanelGetInfo 取当前 serial/尺寸 (任意线程), 交付 serial 不符即被静默丢弃 — 尺寸变化
       (窗口缩放/预览宽拖/页面缩放/DPI) 后按 RESIZE 事件的尺寸重排重交付即可。 */
    /* 打开/激活本插件对该窗口的接管 (仅 UI 线程)。预览面板未开时先展开 (关闭时按打开前状态
       恢复 — 预览本来就关着, 关聊天时连预览一起关); 已激活时幂等。OPEN 事件随后送达 */
    int (XJS_PLUGIN_CALL *PanelOpen)(XjsPluginCtx*, XjsWindowToken window);
    /* 结束接管 (仅 UI 线程; 恢复接管前预览状态)。插件自绘 ✕ 与窗口销毁宿主也会代发 CLOSE;
       OnPanelEvent(CLOSE) 回调内再调 PanelOpen/PanelClose = ERR_STATE (防同步递归) */
    int (XJS_PLUGIN_CALL *PanelClose)(XjsPluginCtx*, XjsWindowToken window);
    /* 当前世代/像素尺寸/缩放 (任意线程; 渲染前取用) */
    int (XJS_PLUGIN_CALL *PanelGetInfo)(XjsPluginCtx*, XjsWindowToken window,
                                        long long* serial, int* w, int* h, float* scale);
    /* 交付整块面板位图 (任意线程; 32bpp BGRA 预乘 alpha 自上而下, stride=字节行距;
       serial/w/h 与当前世代不符 = 静默丢弃; 宿主 CPU 拷贝进本域 — 跨渲染域铁律) */
    int (XJS_PLUGIN_CALL *PanelDeliverBitmap)(XjsPluginCtx*, XjsWindowToken window, long long serial,
                                              int w, int h, const void* bgra, int stride);
    /* 键盘路由开关 (仅 UI 线程): want=1 插件输入框聚焦, 宿主把键盘/IME 让给面板;
       want=0 归还列表/搜索框 (点击面板输入框外时插件应主动归还) */
    int (XJS_PLUGIN_CALL *PanelSetFocus)(XjsPluginCtx*, XjsWindowToken window, int want);
    /* IME 组字/候选窗锚点 (仅 UI 线程; x/y = 面板内容区内像素坐标, 光标移动时调用) */
    int (XJS_PLUGIN_CALL *PanelSetCaret)(XjsPluginCtx*, XjsWindowToken window, int x, int y);

    /* 指定窗口的皮肤 (v4 追加, 与 Panel* 同口径: 取用前先校验 host->size; 仅 UI 线程):
       window=0 = 默认窗口, 其余 = 窗口令牌; JSON 同 GetSkinJson。
       自建窗口要"跟随某窗口皮肤"用它取色, 再订阅 EVT_SKIN 在皮肤变化后重取重绘 */
    int (XJS_PLUGIN_CALL *GetSkinJsonOf)(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap);

    /* 面板内容区矩形 (v4 追加, 与 Panel* 同口径: 取用前先校验 host->size; 仅 UI 线程):
       取本插件对面板的接管矩形 — hwnd = 所属搜索窗口 HWND, x/y/w/h = 面板内容区在该窗口
       客户区内的物理像素矩形 (与 OPEN/RESIZE 事件的 w/h 同口径)。供"真子窗口"型面板
       (WebView2 等自带输入体系的渲染层) 定位/缩放自建子窗口 — 子窗口盖住面板后鼠标键盘
       自然归它, 宿主转发事件与位图交付都不再需要。会话未激活 = ERR_STATE。 */
    int (XJS_PLUGIN_CALL *PanelGetRect)(XjsPluginCtx*, XjsWindowToken window, void** hwnd,
                                        int* x, int* y, int* w, int* h);

    /* ============ 名称式扩展 API 解析 (2026-09-24 表尾追加; 宿主表自此冻结) ============
       拿"设置读写 / 界面操作 / 搜索模式管理"等扩展回调: name → 函数指针, 未知名或旧宿主
       (host->size 不够) = NULL, 插件干净降级。取用前照例校验:
         host->size >= offsetof(XjsPluginHost, QueryApi) + sizeof(void*)
       返回的指针终身有效; 全部仅 UI 线程 (错线程 ERR_THREAD), 启用闸在各 API 入口照常生效。
       名称常量 (XJS_API_*) 与函数指针类型 (XjsApi*) 见下方专节。此后新增宿主能力一律
       "在这里加名字 + 在 SDK 头加类型", 不再扩本表、不再动 ABI 号。 */
    void* (XJS_PLUGIN_CALL *QueryApi)(XjsPluginCtx*, const char* name);
};

/* ==================== 名称式扩展 API (host->QueryApi 按名解析; 默认仅 UI 线程) ====================
 * 线程契约以各条注释为准: 多数接口摸窗口/UI 状态, 错线程调 = ERR_THREAD;
 * nl.sentence / result.dirTree / result.dirChildren 等只读解析或结果集查询型接口任意线程可调;
 * config.get/config.set 走任意线程闸, 但它们只碰插件自己的配置存储。
 * 用法 (Init 里或之后任意时刻):
 *   if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL; // 旧宿主
 *   auto settingsGet = (XjsApiSettingsGet)host->QueryApi(ctx, XJS_API_SETTINGS_GET);
 *   if (settingsGet) { char j[2048]; settingsGet(ctx, 0, j, sizeof(j)); }   // 0 = 默认窗口
 *
 * manifest 没有权限/沙箱模型 (2026-10-27 删): 全部 API 只过启用闸+线程闸, 插件与主程序
 * 同地址空间同权限; JSON 键为中文主键 (与 manifest/配置文件口径一致); 输出 = 调用方缓冲约定;
 * 窗口令牌照旧 (0 = 默认窗口)。设置写入即时生效并落盘; 未知键/非法值 = ERR_ARG (不静默半套)。
 * 运行时搜索模式 (modes.add) 是会话级的, 不写进配置文件 — 要持久模式用清单 "搜索模式" 声明。 */

#define XJS_API_SETTINGS_GET    "settings.get"        /* XjsApiSettingsGet: 每窗设置快照 JSON */
#define XJS_API_SETTINGS_SET    "settings.set"        /* XjsApiSettingsSet: 白名单键写入 (即时生效+落盘) */
#define XJS_API_GLOBAL_GET      "settings.global.get" /* XjsApiGlobalGet: 全局设置子集 JSON */
#define XJS_API_GLOBAL_SET      "settings.global.set" /* XjsApiGlobalSet: 全局白名单键写入 */
#define XJS_API_WINDOWS_ENUM    "windows.enum"        /* XjsApiWindowsEnum: 全部窗口清单 JSON */
#define XJS_API_WINDOW_STATE    "window.state"        /* XjsApiWindowState: 窗口运行态 JSON */
#define XJS_API_WINDOW_CMD      "window.cmd"          /* XjsApiWindowCmd: show | dismiss | minimize/maximize/restore | openSettings */
#define XJS_API_WINDOW_CREATE   "window.create"       /* XjsApiWindowCreate: 按档案建窗 (回传令牌) */
#define XJS_API_WINDOW_ENSURE   "window.ensure"       /* XjsApiWindowEnsure: 按名取持久窗口 (缺则新建并命名) */
#define XJS_API_WINDOW_MOVE     "window.move"         /* XjsApiWindowMove: 按屏幕像素摆窗 (停靠到别个窗口下面用) */
#define XJS_API_MODES_LIST      "modes.list"          /* XjsApiModesList: 该窗口可见模式清单 JSON */
#define XJS_API_MODES_ADD       "modes.add"           /* XjsApiModesAdd: 运行时添加模板型模式 (回传 id) */
#define XJS_API_MODES_REMOVE    "modes.remove"        /* XjsApiModesRemove: 删除自己的运行时模式 */
#define XJS_API_MODES_APPLY     "modes.apply"         /* XjsApiModesApply: 按模式执行搜索 */
#define XJS_API_UI_POST         "ui.post"             /* XjsApiUiPost: 非 Win32 平台把 UI-only 作业编组回 Init 线程 */

typedef int (XJS_PLUGIN_CALL *XjsApiSettingsGet)(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap);
/* settings.set: membersJson = {"视图":"details","页面缩放":150,"皮肤":"dark","预览":true,
   "预览宽度":400,"显示侧栏":true,"侧栏宽度":208,"置顶":false,"语言":"zh|zh-TW|en|ko|th|ms|auto",
   "失焦行为":0,"控制按钮":1,"显示控制按钮":true(旧键=开自动/关不显示),"显示筛选框":true,
   "显示状态栏":true,"任务栏图标":true,"鼠标打开":0,"默认选中":1,
   "搜索模式":"wildcard|regex|sql|lua"} (子集随意; 全部键都要合法, 一个未知即整体拒绝) */
typedef int (XJS_PLUGIN_CALL *XjsApiSettingsSet)(XjsPluginCtx*, XjsWindowToken window, const char* membersJsonUtf8);
typedef int (XJS_PLUGIN_CALL *XjsApiGlobalGet)(XjsPluginCtx*, char* buf, int cap);
/* settings.global.set: {"双击Ctrl目标":""|"默认窗口"|档案名, "绘制引擎":"d2d"|"gdiplus"(重启生效)} */
typedef int (XJS_PLUGIN_CALL *XjsApiGlobalSet)(XjsPluginCtx*, const char* membersJsonUtf8);
/* windows.enum → [{"令牌":n,"名称":"..","主窗":bool,"档案槽":n}] */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowsEnum)(XjsPluginCtx*, char* buf, int cap);
/* window.state → {"令牌","名称","主窗","档案槽","视图","页面缩放","皮肤","预览","预览宽度",
   "显示侧栏","侧栏宽度","置顶","搜索模式","搜索词","结果数","选中数","可见","最小化","最大化","窗口矩形":[l,t,r,b]} */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowState)(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap);
/* window.cmd: "show"=唤起到前台 / "dismiss"=窗口消失统一策略 (主窗藏托盘, 子窗真销毁) /
   "hide"=暂藏 (跟随外部窗口用: 先藏起来, 等那扇窗回前台再 "show"; 不像 dismiss 会把子窗销毁) /
   "openSettings"=打开设置窗并绑定该窗口 /
   "refresh"=按当前条件重新搜索 (与用户按 F5 同一条路, 会重跑整条胶囊链) /
   "back"|"forward"=搜索历史后退/前进 (与 Alt+←/→ 同一个导航栈; 到头 = 什么都不动) */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowCmd)(XjsPluginCtx*, XjsWindowToken window, const char* cmdUtf8);

/* app.quit: 正常退出整个程序 (仅 UI 线程; 与托盘「退出程序」同一条: 置退出标志 + 停事件循环,
   aboutToQuit 里照常保存数据库并关引擎)。用于自动化收尾, 省掉外部杀进程命令行。
   返回 0 = 已受理 (退出随后发生); 违规线程 = ERR_THREAD。 */
#define XJS_API_APP_QUIT        "app.quit"
typedef int (XJS_PLUGIN_CALL *XjsApiAppQuit)(XjsPluginCtx*);

/* app.save_database: 立即把当前索引落盘 (等价设置页/退出时的 SaveSnapshot: 暂停同步→Save→恢复)。
   任意线程; 加载/扫描中拒绝 (不写半成品)。回 JSON {"ok":bool,"path":"..","size":n,"mtime":"..",
   "duration_ms":n,"error":".."}。 */
#define XJS_API_APP_SAVE_DATABASE "app.save_database"
typedef int (XJS_PLUGIN_CALL *XjsApiAppSaveDatabase)(XjsPluginCtx*, char* buf, int cap);

/* app.rebuild_index: 重建索引 (设置-索引页同一条: 停同步→销毁结果→清库→删旧库→重放字段→异步扫描)。
   **仅 UI 线程, 且会清空现有索引**。optsJson = {"确认":true,"盘符":["C:\\",…],"字段":{"文件评分":true,…}}
   盘符缺省/空 = 当前可索引盘 (IndexableDrives, 显式卷根避免空参数提权限制); 字段缺省同重建卡
   (评分/大小/修改/别名开, 创建/访问/属性关)。返回 {"ok":bool,"drives":[..],"scan_started":bool,"error":".."}。 */
#define XJS_API_APP_REBUILD_INDEX "app.rebuild_index"
typedef int (XJS_PLUGIN_CALL *XjsApiAppRebuildIndex)(XjsPluginCtx*, const char* optsJsonUtf8,
                                                     char* buf, int cap);

/* app.process_info: 进程与宿主体检 (任意线程)。JSON: pid/elevated/uptime_s/exe/cwd/command_line/
   app_version/engine_version/engine_state/file_count/db_path/db_size/db_mtime/memory_working_set/
   memory_private/handles/threads/gdi_objects/user_objects/crash_dir。 */
#define XJS_API_APP_PROCESS_INFO "app.process_info"
typedef int (XJS_PLUGIN_CALL *XjsApiAppProcessInfo)(XjsPluginCtx*, char* buf, int cap);
/* window.create: profileNameUtf8 = 窗口档案名 (NULL/空 = 新建空白档案; 档案已开 = 幂等激活)。
   inheritFrom = 新窗尺寸继承自哪个窗口 (0 = 默认窗口); tokenOut (可 NULL) 回传新/存活窗令牌。
   引擎遍历扫描中 = ERR_STATE。 */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowCreate)(XjsPluginCtx*, XjsWindowToken inheritFrom,
                                                  const char* profileNameUtf8, XjsWindowToken* tokenOut);
/* window.ensure: 按名取**持久窗口档案** — 同名存活窗复用(提到前台) → 同名未打开档案按槽重建 →
   都没有时才新建并命名。与 window.create 的区别: create 只认已存在档案 (未知名 = ERR_NOTFOUND),
   ensure 会把名字写进新档案并落盘 (插件开专用窗用这个)。profileNameUtf8 必填; 扫描中 = ERR_STATE。 */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowEnsure)(XjsPluginCtx*, XjsWindowToken inheritFrom,
                                                  const char* profileNameUtf8, XjsWindowToken* tokenOut);
/* window.move: 把该窗口按**屏幕像素**摆到 (x,y) 并改成 w×h (x/y 传 XJS_PLUGIN_KEEP_COORD、
   w/h 传 ≤0 = 该分量保持现值)。宿主按虚拟桌面收敛 (至少留 120×80 在桌内, 与 URL pos=/size= 同一条实现),
   最大化/最小化态先还原再摆。落点写进本窗档案 (关窗即持久, 与用户拖动同口径)。
   用途: 把专用窗停靠到外部对话框下面/上面 (矩形由插件自己探)。 */
#define XJS_PLUGIN_KEEP_COORD (-2147483647)
typedef int (XJS_PLUGIN_CALL *XjsApiWindowMove)(XjsPluginCtx*, XjsWindowToken window,
                                                int x, int y, int w, int h);
/* modes.list → 该窗口可见的全部模式 (用户自定义按作用范围过滤 + 插件模式):
   [{"标识":"..","名称":"..","简介":"..","类型":"wildcard|regex|sql|lua","模板":"..",
     "来源":"用户|插件:<插件id>"}] — 标识 = modes.apply/modes.remove 吃的模式来源 id */
typedef int (XJS_PLUGIN_CALL *XjsApiModesList)(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap);
/* modes.add (模板型, 会话级): defJson = {"名称":"..(≤64字,必填)","简介":"..(≤256)",
   "类型":"wildcard|regex|sql|lua","模板":"..(≤2048,必填,原样执行的查询)"}
   → buf 回传 {"标识":"p:<插件id>:<序>"}; 声明 searchModes 能力才可调 */
typedef int (XJS_PLUGIN_CALL *XjsApiModesAdd)(XjsPluginCtx*, XjsWindowToken window,
                                              const char* defJsonUtf8, char* buf, int cap);
/* modes.remove: 只能删自己 modes.add 的 id; 用户自定义/清单声明模式不归 API 管 */
typedef int (XJS_PLUGIN_CALL *XjsApiModesRemove)(XjsPluginCtx*, const char* modeIdUtf8);
/* modes.apply (语义 = 用户在药丸菜单点了这个模式): 模板型 → inputUtf8 (NULL = 框内现词)
   置入搜索框并转托管标签执行; 接管型 (无模板) → 回调该插件 OnSearchMode */
typedef int (XJS_PLUGIN_CALL *XjsApiModesApply)(XjsPluginCtx*, XjsWindowToken window,
                                                const char* modeIdUtf8, const char* inputUtf8);

/* ui.post: 供非 Win32 平台的插件把 UI-only 作业投到 Init 所在的宿主线程。
   fn 在宿主 UI 线程执行并返回非 0 时，本调用把该值原样返回；timeoutMs ≤ 0 = 不限时。
   Windows 宿主保留插件自建 message-only 窗口的旧通道，不强制走这里。 */
typedef int (XJS_PLUGIN_CALL *XjsApiUiPost)(XjsPluginCtx*,
                                           int (XJS_PLUGIN_CALL *fn)(void*), void* user,
                                           unsigned timeoutMs);

/* ---- 插件互操作桥梁 (2026-09-24; 恒 UI 线程; 经 QueryApi 解析) ----
 * 发现: plugins.list / plugins.state — "有没有某个插件 / 启用没有" 查这两个;
 * 消息: msg.send (点对点同步, 带回复) / msg.broadcast (广播, 不收集回复)。
 * 收信 = 可选导出 XjsPlugin_OnPluginMessage (见导出面节)。消息一律经宿主中转:
 * 启停闸门/身份(fromId 不可伪造)/线程契约宿主统一把守, 插件之间不直连。
 * 配套事件 XJS_PLUGIN_EVT_PLUGINS (Subscribe): 同伴上线/下线/重扫后收到纯信号, 重查 plugins.list。 */

#define XJS_API_PLUGINS_LIST    "plugins.list"   /* XjsApiPluginsList: 注册表清单 (含禁用/清单错误项) */
#define XJS_API_PLUGINS_STATE   "plugins.state"  /* XjsApiPluginsState: 单插件 存在/启用/加载态 */
#define XJS_API_MSG_SEND        "msg.send"       /* XjsApiMsgSend: 点对点同步消息 (带回复) */
#define XJS_API_MSG_BROADCAST   "msg.broadcast"  /* XjsApiMsgBroadcast: 广播 (无回复, 不达自己) */

/* plugins.list → (按标识排序) [{"标识":"..","名称":"..","版本":"..","作者":"..","简介":"..",
   "类型":"library|app","启用":bool,"已加载":bool}] */
typedef int (XJS_PLUGIN_CALL *XjsApiPluginsList)(XjsPluginCtx*, char* buf, int cap);
/* plugins.state: id 未扫描到也返回 OK → {"存在":false}; 找到 →
   {"存在":true,"启用":bool,"已加载":bool,"名称":"..","版本":"..","作者":"..","简介":"..","类型":"library|app"} */
typedef int (XJS_PLUGIN_CALL *XjsApiPluginsState)(XjsPluginCtx*, const char* idUtf8, char* buf, int cap);
/* msg.send: jsonUtf8 = 载荷 (UTF-8 ≤1MB, 内容双方自定, 建议 JSON); 同步调目标的 OnPluginMessage,
   返回它写的回复字节数 (0 = 无回复; 负值 = 目标报告的错误)。目标未扫描 = ERR_NOTFOUND;
   禁用/未加载/没导出收信口 = ERR_STATE; A↔B 互发递归上限 16 层 (超 = ERR_STATE 干净失败)。 */
typedef int (XJS_PLUGIN_CALL *XjsApiMsgSend)(XjsPluginCtx*, const char* targetIdUtf8,
                                             const char* jsonUtf8, char* buf, int cap);
/* msg.broadcast: 送达全部"启用且已加载且导出 OnPluginMessage"的插件 (不含自己), 不收集回复 */
typedef int (XJS_PLUGIN_CALL *XjsApiMsgBroadcast)(XjsPluginCtx*, const char* jsonUtf8);

/* skins.list: 可用皮肤名清单 (仅 UI 线程; 2026-09-24 表尾追加的名字式扩展 API)
   → ["名称",…] (扫描 skin 目录)。换肤走 settings.set 的 "皮肤" 键, 名字必须取自这里
   (未知名 = ERR_NOTFOUND 整体拒绝), 插件先查清单再写 */
#define XJS_API_SKINS_LIST      "skins.list"
typedef int (XJS_PLUGIN_CALL *XjsApiSkinsList)(XjsPluginCtx*, char* buf, int cap);

/* window.selection: 某窗口当前选中集 (仅 UI 线程; 2026-09-24 表尾追加)
   → {"窗口名称":"..","选中数":n,"文件ID":[id,…]}
   选中按 FileId 记在引擎结果对象里 (与列表顺序无关), 引擎数据即事实源 —
   路径/名称/大小插件经 xjs_db_GetPath/GetName 自取 (照 OnCommand 的 FileId 口径)。
   maxIds ≤0 = 不限量; 传正数只回传前 maxIds 个 ID (选中数仍是全量, 防巨选区撑爆缓冲) */
#define XJS_API_WINDOW_SELECTION "window.selection"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowSelection)(XjsPluginCtx*, XjsWindowToken window,
                                                     int maxIds, char* buf, int cap);

/* langs.list: 可用界面语言清单 (仅 UI 线程; 2026-09-24 表尾追加)
   → [{"代码":"zh","名称":"简体中文"},…] (名称恒母语显示; 代码 = settings.set
   "语言" 键的合法值; "auto"=跟随系统不在此列但任何时刻可写)。
   查询当前值/切换走 settings.get / settings.set 的 "语言" 键 — 与换肤 (skins.list
   + settings.set "皮肤") 同一套分工: 清单查有效值, 写入走设置白名单 */
#define XJS_API_LANGS_LIST      "langs.list"
typedef int (XJS_PLUGIN_CALL *XjsApiLangsList)(XjsPluginCtx*, char* buf, int cap);

/* window.result: 某窗口的结果对象裸指针 (仅 UI 线程; 2026-09-26 表尾追加)
   → 所属窗口的 xjs_result* (列表数据即它)。直连引擎的插件拿它自己调引擎 (照 OnEvent
   的 result 口径: xjs_result_GetCount/GetFileId/ResetFileId…), 典型用法 = 在私有结果
   的 XJS_RESULT_EVENT_COMPLETE 回调里把 ID 全集 xjs_result_ResetFileId 进窗口列表。
   返回 NULL = 窗口不存在/旧宿主/插件被禁用; 指针仅在窗口存活期有效, 跨线程使用前
   自查 xjs_result_IsEffective (窗口销毁即失效, 不得长期缓存)。 */
#define XJS_API_WINDOW_RESULT   "window.result"
struct xjs_result;   /* 引擎结果对象 (typedef struct xjs_result xjs_result, 完整定义 xunjieso.h) */
struct xjs_engine;
typedef xjs_result* (XJS_PLUGIN_CALL *XjsApiWindowResult)(XjsPluginCtx*, XjsWindowToken window);

/* result.dirTree: 当前结果集的目录层级树全量聚合 (2026-12-26 表尾追加; **任意线程**; 只读)
 * ============================================================================
 * 公平性口径: 这类"结果集目录层级/占用聚合"是通用插件能力, 不再只由 lua-chart 脚本私有实现 ——
 *   宿主 API(result.dirTree)、插件公共实现(插件/公共/xjs_result_tree.h 的
 *   xjs_plugin::BuildResultDirTree)与 Lua 图表的 files.tree() 共用同一份算法与输出,
 *   任何原生插件都能直接调用, 任何 Lua 脚本都能通过 files.tree() 取到同一棵数。
 * 输入 req (structSize 必填; 字段先校验再读):
 *   result = xjs_result* (window.result 或事件回调拿到的结果对象句柄; 必须仍有效)
 *   engine = xjs_engine* (可 NULL = 默认引擎)
 *   maxNodes / maxChildren / maxDepth <=0 = 默认 2400 / 16 / 10
 *   fullFileLimit: 结果行数 <= 此值时每目录保留全部直属文件; 0 = 默认 400; <0 = 关闭
 *   total: >0 = 调用方给定的结果行数快照; <=0 = 从 result 读取
 *   progress/progressUser (可空): 全量扫描期间在调用线程同步回调, 返回非 0 请求取消;
 *      取消时本 API 返回 XJS_PLUGIN_ERR_STATE。
 * 输出 (调用方缓冲约定; UTF-8 JSON; 空 buf/cap 只报所需字节数 —— 注意会完整扫描一次):
 *   {"total":N,"files":N,"sum":N,"dirs":N,"tree":{...}}
 *   目录节点 {"kind":"dir","name":"..","folder":"..","size":N,"count":N,
 *             "restSize":N,"restCount":N,"children":[...]}
 *   文件节点 {"kind":"file","id":N,"name":"..","size":N,"mtime":N}
 *   每层 children + rest 恒等于节点总值(size/count); 目录/文件按占用降序。
 * 这是只读引擎数据, 不碰窗口/UI, 工作线程可直接调用; 但全量扫描较重, 建议在插件工作线程调用。
 * 需要结构化节点/进度取消的原生插件可直接 include 插件/公共/xjs_result_tree.h。
 */
typedef struct XjsDirTreeReq {
    unsigned int structSize;             /* = sizeof(XjsDirTreeReq) */
    struct xjs_result* result;           /* 引擎结果对象 (必填) */
    struct xjs_engine* engine;           /* NULL = 默认引擎 */
    int maxNodes;                        /* <=0 用默认 2400 */
    int maxChildren;                     /* <=0 用默认 16 */
    int maxDepth;                        /* <=0 用默认 10 */
    int fullFileLimit;                   /* 0 用默认 400; <0 关闭小结果全文件模式 */
    int total;                           /* <=0 从 result 读取 */
    int flags;                           /* 保留 0 */
    int (XJS_PLUGIN_CALL *progress)(void* user, long long done, long long total);
    void* progressUser;
} XjsDirTreeReq;
#define XJS_API_RESULT_DIR_TREE "result.dirTree"
typedef int (XJS_PLUGIN_CALL *XjsApiResultDirTree)(XjsPluginCtx*, const XjsDirTreeReq* req,
                                                    char* buf, int cap);

/* result.dirChildren: 当前结果集中某个目录的直属子项（"其余"展开；2026-12-27 表尾追加; 任意线程; 只读）
 * ============================================================================
 * result.dirTree 的配套公共能力: 树里因 maxChildren/maxNodes 预算折叠的 "其余" 可以点开,
 * 用本 API 拿到真实的直接子目录与直属文件（每个都带大小/数量/文件ID），不再是一块黑洞。
 * 同一实现经 插件/公共/xjs_result_tree.h 的 xjs_plugin::BuildResultDirChildren 对所有原生插件开放,
 * Lua 图表的 files.dirChildren(folder[, offset, limit]) 也走同一宿主 API。
 * 输入 req (structSize 必填):
 *   result / engine / total / progress / progressUser 同 result.dirTree
 *   folder = UTF-8 目标目录规范路径（目录树节点的 folder 字段；空串 = 合成根的直接一级范围）
 *   offset = 分页起点（0 起）; limit <=0 默认 2000, 上限 20000
 * 输出 (UTF-8 JSON):
 *   {"total":N,"files":N,"sum":N,"count":N,"dirs":N,"offset":N,"hasMore":bool,
 *    "items":[{"kind":"dir","name":"..","folder":"..","size":N,"count":N},
 *             {"kind":"file","id":N,"name":"..","size":N,"mtime":N}, ...]}
 *   items 按占用降序（同大小目录优先于文件）；count = 直属子项总数（目录+文件）。
 * 这是只读引擎数据, 不碰窗口/UI, 工作线程可直接调用。
 */
typedef struct XjsDirChildrenReq {
    unsigned int structSize;             /* = sizeof(XjsDirChildrenReq) */
    struct xjs_result* result;           /* 引擎结果对象 (必填) */
    struct xjs_engine* engine;           /* NULL = 默认引擎 */
    const char* folder;                  /* 目标目录 (UTF-8, 可空串 = 合成根) */
    int offset;                          /* 分页起点, <0 按 0 */
    int limit;                           /* <=0 默认 2000, 上限 20000 */
    int total;                           /* <=0 从 result 读取 */
    int flags;                           /* 保留 0 */
    int (XJS_PLUGIN_CALL *progress)(void* user, long long done, long long total);
    void* progressUser;
} XjsDirChildrenReq;
#define XJS_API_RESULT_DIR_CHILDREN "result.dirChildren"
typedef int (XJS_PLUGIN_CALL *XjsApiResultDirChildren)(XjsPluginCtx*,
                                                        const XjsDirChildrenReq* req,
                                                        char* buf, int cap);

/* data.version: 宿主统一数据变更中心当前版本 (2026-12-27 表尾追加; **任意线程**; 只读)
 * 输出 (UTF-8 JSON): {"epoch":N,"revision":N}
 *   epoch = 整代标识（加载/重建/清库/盘清理时递增）；revision = 单调递增修订号。
 *   两字段都为 JSON number（double 安全范围内；宿主/引擎内部用 64 位整数）。 */
#define XJS_API_DATA_VERSION "data.version"
typedef int (XJS_PLUGIN_CALL *XjsApiDataVersion)(XjsPluginCtx*, char* buf, int cap);

/* data.changesSince: 从游标 (epoch, revision) 拉取后续变化 (2026-12-27 表尾追加; **任意线程**; 只读)
 * 触发方式: 宿主只在插件通过 data.watch 声明了订阅域、且新变化命中该域时，按合并/节流窗口
 *   派发 XJS_PLUGIN_EVT_SYNC 纯信号（进程级, window=0, result=NULL），不再每次文件同步都推送；
 *   插件收到后按自己保存的游标调用本 API；不把大 JSON 塞进事件本身。
 * 输入 req (structSize 必填):
 *   epoch / revision = 上次保存的游标（首次传 epoch=0, revision=0 或先调 data.version 取基线）
 *   limit <=0 默认 256, 上限 1000（按条分页，hasMore=true 时用返回的 revision 继续拉）
 * 输出 (UTF-8 JSON):
 *   {"epoch":N,"from":N,"revision":N,"full":bool,"hasMore":bool,
 *    "changes":[{"rev":N,"type":"create|modify|delete|rename|reset","reason":"sync|host|gap|...",
 *                "path":"..","oldPath":".."(rename),"isDir":bool,"subtree":bool(目录删除/重命名),
 *                "id":N,"deletedCount":N,"deletedIds":[..](最多 256 条),"deletedIdsTruncated":bool,
 *                "sizeBefore":N,"sizeAfter":N}, ...]}
 *   full=true（epoch 不符 / 游标过旧已被日志覆盖 / 跳号或溢出）: changes 为空，调用方应
 *   把所有缓存视为失效并从当前 revision 重新开始（重查结果/目录树/脚本重排）。
 * 这是只读宿主快照，不碰窗口/UI，工作线程可直接调用。
 */
typedef struct XjsDataChangesReq {
    unsigned int structSize;             /* = sizeof(XjsDataChangesReq) */
    long long epoch;                     /* 上次保存的 epoch */
    long long revision;                  /* 上次保存的 revision */
    int limit;                           /* <=0 默认 256; 上限 1000 */
    int flags;                           /* 保留 0 */
} XjsDataChangesReq;
#define XJS_API_DATA_CHANGES_SINCE "data.changesSince"
typedef int (XJS_PLUGIN_CALL *XjsApiDataChangesSince)(XjsPluginCtx*,
                                                       const XjsDataChangesReq* req,
                                                       char* buf, int cap);

/* data.watch: 声明本插件关心哪些数据变化（2026-12-27 表尾追加; **任意线程**; 覆盖式订阅）
 * 输入 scopeJsonUtf8 (UTF-8 JSON):
 *   NULL / "" / {"enabled":false}  = 取消订阅（宿主不再向本插件派发 SYNC）
 *   {"all":true}                    = 关注全部变化（未声明订阅域时的缺省行为；仍受合并/节流约束）
 *   {"paths":["D:\\dir","E:\\file"],"epoch":N,"revision":N}
 *                                   = 只关心这些目录/文件根下的变化（含父目录整棵删除/重命名）；
 *                                     epoch/revision 可选 = 订阅者已处理到的数据游标，
 *                                     若游标之后已有命中变化，宿主会补一次派发（防止搜索期间漏变化）。
 * 宿主只在“有订阅且命中”时派发 XJS_PLUGIN_EVT_SYNC，并合并短时间窗内的多条变化；
 * 没有订阅或变化与订阅域无关时只记变更日志、不派发、不唤醒插件。
 * 返回 XJS_PLUGIN_OK / XJS_PLUGIN_ERR_ARG。 */
#define XJS_API_DATA_WATCH "data.watch"
typedef int (XJS_PLUGIN_CALL *XjsApiDataWatch)(XjsPluginCtx*, const char* scopeJsonUtf8);

/* drag.lastPaths: 最近一次宿主列表拖出会话的文件路径快照 (仅 UI 线程; 2026-09-29 表尾追加)
   → 返回值 = 该会话结束时刻 (GetTickCount 刻度; 0 = 宿主从未拖出过/旧宿主/插件被禁);
   *paths / *count 传出只读路径数组 (宿主持有, 下次拖出前有效, 插件不得长期缓存)。
   用途 = AI 面板接收文件拖放: CF_HDROP 过了 WebView2 沙箱页面里只剩文件名, 按名匹配
   这份快照回填完整路径; 时效插件自判 (拖出结束太久 = 大概率别的来源拖的, 建议弃用) */
#define XJS_API_DRAG_PATHS      "drag.lastPaths"
typedef unsigned long (XJS_PLUGIN_CALL *XjsApiDragPaths)(XjsPluginCtx*,
                                                         const wchar_t* const** paths,
                                                         unsigned long* count);

/* config.get: 本插件声明式配置的生效值全集 (2026-10-12 表尾追加; 任意线程, 与存储组同口径)
   → {"键":"值",…} — 键 = manifest "配置" 数组里各项的 "键" (分组/按钮不存值故不出现),
   值恒字符串形: 开关 "0"/"1", 整数十进制, 下拉=选项 "值", 文本原文; 用户没改过的项
   回清单声明的 "默认"。宿主写入前已按类型校验 (取值域/选项白名单/长度), 插件读到即合法,
   不必二次防御。改动通知见可选导出 XjsPlugin_OnConfigChanged (没导出就在用时现取一次)。
   写入 = 下面的 config.set (同一个存储、同一套校验)。 */
#define XJS_API_CONFIG_GET      "config.get"
typedef int (XJS_PLUGIN_CALL *XjsApiConfigGet)(XjsPluginCtx*, char* buf, int cap);
/* config.set: 插件写自己的声明式配置 — {"键":值,…} (值可写字符串/数字/布尔, 宿主统一归成存储形;
   子集随意)。用途 = 插件界面里也有同一个开关时 (如下拉换排序方式), 与商城详情页共用一份存储,
   不各存各的。先整体验证再统一应用: 未知键 = ERR_NOTFOUND, 值非法 (越界/不在选项内) =
   ERR_ARG, 两种都不落任何一项。不回调自己的 OnConfigChanged。 */
#define XJS_API_CONFIG_SET      "config.set"
typedef int (XJS_PLUGIN_CALL *XjsApiConfigSet)(XjsPluginCtx*, const char* membersJsonUtf8);

/* sidebar.set: 推送本插件的侧栏分组模型 (2026-10-26 表尾追加; 仅 UI 线程; 需清单 "能力":["sidebar"])
   语义 = 全量替换: 推过一次, 清单 "侧栏" 静态声明整组让位 (数据语义 — 计数/选中/容量 — 只在
   代码里活得了, 静/动两源并存没有意义); 推空数组 "[]" = 清空本插件侧栏。
   模型 (中文键, 与清单 "侧栏" 同一套):
     [{"标识":"filters",    // 分组标识, 可省; 用户折叠/排序按它记组 (缺省 = 分组标题文字)
       "分组":"快速过滤",    // 可空 = 不画标题行 (项直接排; 没有标题行也就没有折叠/拖动入口)
       "项":[
        {"标识":"all",       // 点击回传 OnCommand 的 cmdId (缺省 = 标题文字)
         "标题":"所有文件",   // 必填, 缺 = 整项忽略
         "图标":"📁",         // 可省; 界面字体画的字形 (emoji 以单色轮廓渲染), 颜色随 图标色
         "图标色":"#5aa2ff",  // 可省; #RRGGBB, 非法回落主题色
         "图标路径":"D:\\x",  // 可省 (2026-10-27); 给了 = 画这个路径在资源管理器里的真实图标
                              //        (宿主提取并缓存, 字形让位; 提取失败回落字形)
         "图标文件":"logo.png", // 可省 (2026-10-27); 插件自备图片 (PNG/JPG 等), 相对路径按插件目录
                              //        补全; 四路优先级 = 图标分类 > 图标文件 > 图标路径 > 字形, 失败顺延
         "图标分类":"图片",    // 可省 (2026-12-01); 分类名: 宿主按用户在 设置-分类与别名 里给该分类
                              //        选的图标画 (未选才顺延图标文件/图标路径/字形), 插件不碰图标路径
         "徽标":"45.8w",      // 可省; 右缘徽标文本, 数字格式化归插件
         "容量":62,           // 可省; 0..100 画容量条 (有容量条时徽标让位, 一行只画一样)
         "容量色":"#e74c3c",  // 可省; 容量条填充色, 非法回落主题 accent
         "选中":true},        // 可省; 选中高亮 (语义归插件, 宿主只管画)
        …]},…]
   上限: 单插件 ≤16 组、每组 ≤64 项 (超限截断)。语法错/不是数组 = ERR_ARG 整包拒绝, 不落半套。
   分组标题行 = 宿主给用户的入口: 单击折叠/展开, 按住拖动调整分组顺序 (跨插件也可); 顺序与折叠态
   是用户界面偏好, 宿主自己持久化, 不会回写你的模型。分组标识会随标题变化而变时请给稳定的 "标识"。
   点击项 = 宿主回调既有 OnCommand(cmdId=项 标识, 窗口令牌, fileIds=NULL, kind=XJS_PLUGIN_CTX_NONE);
   推送后内容变化宿主自行全窗重绘 (侧栏出现/消失会平移列表区), 插件无需另行失效。
   把文件/文件夹拖到本组上 = 可选导出 XjsPlugin_OnDrop(kind="sidebar", target=项或分组 标识)。 */
#define XJS_API_SIDEBAR_SET     "sidebar.set"
typedef int (XJS_PLUGIN_CALL *XjsApiSidebarSet)(XjsPluginCtx*, const char* groupsJsonUtf8);

/* hosted.folders: 以一组目录为本次搜索范围 (2026-10-26 表尾追加; 仅 UI 线程; 免能力位)
   语义 = 用户在列表右键"搜索此文件夹" / Shift+Enter / 中键: 目录并成**一颗** `@路径:` 胶囊
   (链上已有路径胶囊则并入同一颗), 框内纯文字让位清空、其它胶囊全保留, 随即按整链重搜并记历史。
   用途 = 插件侧栏的"常用位置 / 最近目录"点一下就在该目录里搜 —— 与宿主那条入口同一落点,
   插件不必自己拼 `@路径:` 文本 (拼文本遇到链上已有路径胶囊 = 两颗 AND 恒空)。
   pathsJson = ["D:\\x","E:\\y"] (UTF-8 JSON 数组); 条目必须是当前真实存在的目录,
   不存在的跳过; 一个有效目录都没有 = ERR_NOTFOUND; 成功 = OK (重绘/重搜/历史都由宿主做)。
   **pathsJson = [] = 只清临时范围**: 摘掉链上所有 `@路径:` 胶囊, 纯文字/分类/时间/文件名
   等其它条件全保留, 随即按剩余链重搜; 这是撤销 set_scope 的入口, 不会清整条链。 */
#define XJS_API_HOSTED_FOLDERS  "hosted.folders"
typedef int (XJS_PLUGIN_CALL *XjsApiHostedFolders)(XjsPluginCtx*, XjsWindowToken window,
                                                   const char* pathsJsonUtf8);

/* hosted.toggle: 往某一档胶囊里"增/减/查"一个值 (2026-10-27 表尾追加; 仅 UI 线程; 免能力位)
   一颗胶囊内的多个值用 `|` 连写 = **或** (分类档编译成 `FileType IN (…)`, 路径档 = 多目录)。
   侧栏点选多值就靠它: 连点两个分类得到并集, 而**不是**往链上挂两颗胶囊 (链是逐段 AND,
   两个不同分类两颗胶囊 = 恒空 —— 2026-10-27 用户实锤"点两下就啥也没有了")。
   dimUtf8 = 档别名 (`分类` / `路径` / `扩展名` …; 与手打 `@分类:` 同一份识别表, 忽略大小写);
   valueUtf8 = 值 (op=3 时可用 `|` 一次给多个);
   op = 0 切换(已有则去/没有则加) / 1 只加 / 2 只去 / 3 整体替换(空串 = 摘掉这颗) / 4 只查(不动链不重搜);
   buf 回传处理后的值清单 JSON ["文件夹","办公"] —— 画选中态用它, 插件不必自己维护影子状态。
   语义: 链上第一颗该档胶囊就是合并目标 (同档只保留一颗); 变化即时重跑整链并记历史。
   回假(负错误码) = 档不存在 / 这个值在这一档读不懂 (分类名不在筛选器词典、路径不像目录) ——
   链一个字都不动。op=4 只查: 档不存在也回 OK + 空数组。 */
#define XJS_API_HOSTED_TOGGLE   "hosted.toggle"
/* 本条**会改链**: 调用方不得走"buf=NULL 探大小 → 再填"的两步取回 —— 那会把切换完整执行两遍
   (有则去/无则加跑两次 = 原样弹回, 2026-11-08 MCP 服务插件实测实锤)。单次调用给足缓冲。 */
typedef int (XJS_PLUGIN_CALL *XjsApiHostedToggle)(XjsPluginCtx*, XjsWindowToken window,
                                                  const char* dimUtf8, const char* valueUtf8,
                                                  int op, char* buf, int cap);

/* hosted.chain: 该窗口**整条查询链**的人话形 (2026-10-27 表尾追加; 仅 UI 线程; 免能力位)
   → {"文本":"@分类:文件夹 @路径:D:\\x 报告"} —— 胶囊按"当初怎么打出来的"逐颗写回, 尾词在前,
   与搜索历史里存的是同一个形状。**把它塞回 SearchSetText 就能原样重建整条链** (切段判定认得
   每个 `@前缀:`), 所以"保存当前搜索 / 复制查询"用它 —— window.state 的 "搜索词" 只是框内文字,
   不含胶囊。空框 = {"文本":""}。 */
#define XJS_API_HOSTED_CHAIN    "hosted.chain"
typedef int (XJS_PLUGIN_CALL *XjsApiHostedChain)(XjsPluginCtx*, XjsWindowToken window,
                                                 char* buf, int cap);

/* ui.input: 弹宿主的单行输入对话框, **同步**拿到用户输入 (2026-10-27 表尾追加; 仅 UI 线程; 免能力位)
   语义 = "要一个值才能往下走": 插件在侧栏/菜单回调里直接调, 宿主内部走自己的模态泵, 返回时就有结果。
   titleUtf8 / descUtf8 / placeholderUtf8 可 NULL; initialUtf8 可 NULL (= 空)。
   返回: 1 = 确定, *buf = 用户输入 (UTF-8, 空串也是合法值); 0 = 取消/Esc/点窗外; 负值 = 错误码。
   **不要在宿主回调里套娃** (询问框/规则编辑框/面板事件里再调) —— 已有同步泵在跑 = 返回 0。
   宿主不校验内容语义 (插件自己按需 trim/长度/合法性), 这里只负责"拿到用户敲的字"。 */
#define XJS_API_UI_INPUT        "ui.input"
typedef int (XJS_PLUGIN_CALL *XjsApiUiInput)(XjsPluginCtx*, XjsWindowToken window,
                                             const char* titleUtf8, const char* descUtf8,
                                             const char* initialUtf8, const char* placeholderUtf8,
                                             char* buf, int cap);

/* panel.widget: 预览接管面板的**宿主容器**（2026-12-08 追加；仅 UI 线程；需能力位
   "preview-panel"）。返回值是宿主为该窗口单独持有的 QWidget*，插件可把自己的 Qt 控件树
   挂进去；窗口关闭 / 面板 CLOSE 时宿主销毁容器，插件不得缓存裸指针。
   ---- 多窗口口径 ----
   每个 XjsWindowToken 各自一个容器（由 XjsHostWindow 持有），Get(window) 只返该窗容器；
   不允许把主窗容器复用给副窗。容器几何由宿主按 Layout.preview 内容区同步，插件收到
   XJS_PANEL_RESIZE 后不需要再 setGeometry。
   ---- ABI ----
   QueryApi 的返回值是 XjsApiPanelWidget*（不是 QWidget*），插件先校验 structSize 再取 Get；
   宿主未实现 / 旧宿主 → QueryApi 返回 NULL，插件应回退到 PanelDeliverBitmap 或直接不显示。 */
#define XJS_API_PANEL_WIDGET    "panel.widget"
typedef void* (XJS_PLUGIN_CALL *XjsApiPanelWidgetGet)(XjsPluginCtx*, XjsWindowToken window);
typedef struct XjsApiPanelWidget {
    unsigned int structSize;
    XjsApiPanelWidgetGet Get;
} XjsApiPanelWidget;

/* url.run: 把一条 `snailsearch://<action>?<params>` **当命令执行** (2026-10-28 表尾追加;
   仅 UI 线程; 需能力位 "urlCommand")。语义与外部投递同一份实现 (解析器/应用函数都是同一个),
   所以"URL 协议能改的一切"插件一条串都能改 —— 外观/视图/缩放/排序/搜索范围/筛选/匹配开关/
   窗口尺寸位置 全在里面, **不需要注册 URL 协议, 也不经过命令行**。
   ---- 与外部投递不同的四条口径 (都为了"插件不是用户"这件事) ----
   ① **目标窗 = window 令牌** (0 = 主窗); `action`/`win=`/`save=`/`ql=` 一律忽略 —— 插件手里有令牌,
      不该也不能借这条串"建窗"或"作用到别人的窗";
   ② **配置类参数默认不生效**, 必须自己写 `force=all` 或 `force=skin,view,...` —— 用户手工调过的
      皮肤/尺寸/视图/排序不能被插件悄悄改回默认 (与外部"已存在窗口"同一条闸);
      `q=/ms=/cleartags=` 这类搜索参数不受此闸, 照常执行;
   ③ **要用户确认的参数直接拒** (`hotkey=` / `addmode=` / `delmode=`): 插件 API 是同步调用,
      中途弹模态确认框会把插件卡住 —— 这几样请走 URL 协议或让用户在设置页改;
   ④ **`run=` 拒** (执行本机程序): 插件要打开文件请自己 ShellExecute, 不借宿主"确认后执行"的通道。
      `reveal=/props=/settings=` 照常可用 (只定位/看属性/开设置窗)。
   由本调用引发的搜索**不会再回调** `searchInputIntercept` (防插件自咬)。
   返回 XJS_PLUGIN_OK = 已执行 (err 里可能仍有"force 含未知项"这类提示); 负值 = 拒绝/解析失败,
   原因写进 err (UTF-8, 可为空)。 */
#define XJS_API_URL_RUN         "url.run"
typedef int (XJS_PLUGIN_CALL *XjsApiUrlRun)(XjsPluginCtx*, XjsWindowToken window,
                                            const char* urlUtf8, char* err, int errCap);

/* window.capture: 某搜索窗口当前帧 PNG (仅 UI 线程; 2026-11-08 表尾追加; 只读)
   → >0 = PNG 字节数 (buf==NULL/cap<=0 = 只报所需大小不写 buf, 两段式), <=0 = ERR_*;
   *wOut / *hOut 回像素尺寸 (可 NULL 不收)。抓的是"最后一次 WM_PAINT 画的帧":
   可见窗 (含被遮挡/后台) = PrintWindow(PW_RENDERFULLCONTENT) DWM 直取, 不抢前台、
   不触发 WM_PRINT; 隐藏/最小化 (托盘) 时 DWM 无内容 → UI 线程内临时 SW_SHOWNOACTIVATE
   亮一下 + RDW_UPDATENOW 同步重绘一帧 → 抓 → 按原样还原 (隐藏回隐藏/最小化回最小化) —
   同一调用栈 Show→画→抓→还原不回消息泵, 闪现概率极低。
   GPU 全离屏"画进内存位图"已被 2026-09-16 探针实锤否决 (钟罩抓帧注释), 本 API 不走那条路。 */
#define XJS_API_WINDOW_CAPTURE  "window.capture"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowCapture)(XjsPluginCtx*, XjsWindowToken window,
                                                   int* wOut, int* hOut, char* buf, int cap);

/* window.select: 让某一窗"像被用户点过一样" (仅 UI 线程; 2026-11-08 表尾追加)
   读选中集是 window.selection, 这一条是**写**: 落点在 xjs_list.cpp XjsListGesture, 与鼠标点击、
   方向键共用同一批原语 —— 选中恒写引擎结果对象, 收尾恒刷新预览面板 + 整窗重绘。所以插件点一行,
   用户屏幕上那一行就亮起、预览就跟着换, 与他自己点一下完全同形 (不是"后台状态")。
   req->op (中文, NULL/空 = "替换"):
     "替换"=先清空再按 ids/paths 选中 · "追加"·"移除"·"清空"·"全选"
     "区间"=按 0基行号 row..rowTo (行号 = 列表**当前显示序**, 随排序变; 跨查询不可缓存)
     "移动"=焦点行 ±step 行 (jump 1/2 = 直接跳首/末行; EXTEND = Shift+方向键那样扩选)
     "展开"=SQL 聚合树的组行展开/折叠 (同 →/← 键, row = 组行行号)
   → {"操作","行号","焦点行","选中数","结果行数","未命中","文件ID":[…],"路径","名称"}
   "行号"/"路径"/"名称" = 首个目标 (没命中 = -1/空串); "选中数"恒全量, "文件ID"按 idCap 截断。
   窗口不存在/令牌失效 = ERR_NOTFOUND; 结果对象还没建 (启动极早期) = ERR_STATE。 */
typedef struct XjsSelectReq {
    unsigned int structSize;   /* = sizeof(XjsSelectReq); 宿主按它挡"新结构跑旧宿主" */
    const char*  op;           /* 见上; UTF-8 */
    const char*  idsJson;      /* "[12,34]" 按引擎 FileId 寻址 (可 NULL) */
    const char*  pathsJson;    /* ["D:\\a.txt"] 按路径寻址 (可 NULL; 与 idsJson 同时给 = 合并) */
    int          row;          /* 区间/展开 首行 (0基) */
    int          rowTo;        /* 区间末行 (<0 = 只取 row 那一行) */
    int          step;         /* 移动步长 (行; ±1 = ↑↓, ±10 = PgUp/PgDn) */
    int          jump;         /* 移动: 0=按步长 1=跳首行(Home) 2=跳末行(End) */
    int          flags;        /* XJS_SELECT_* 按位"关掉/附加", 0 = 用户点行的默认手感 */
    int          idCap;        /* 回包最多带几条选中 ID (≤0 = 64; 全选 451 万不拼整表) */
} XjsSelectReq;
enum {
    XJS_SELECT_NO_SCROLL = 1,  /* 不把目标行滚进视口 (默认滚) */
    XJS_SELECT_EXTEND    = 2,  /* 移动 = 从锚点扩选 (Shift+方向键语义) */
    XJS_SELECT_NO_FOCUS  = 4   /* 不把键盘焦点交给列表 (默认交, 同用户点过行) */
};
#define XJS_API_WINDOW_SELECT   "window.select"
/* 本条会改选中集: 同 hosted.toggle, 不许两步取回 (跑两遍 = 区间/移动类操作位移翻倍)。 */
typedef int (XJS_PLUGIN_CALL *XjsApiWindowSelect)(XjsPluginCtx*, XjsWindowToken window,
                                                  const XjsSelectReq* req, char* buf, int cap);

/* window.fileMenu: 在插件自绘整页（list.paint 整块视图）里复刻原生列表的右键菜单。
   落点与原生列表右键同一套：找行 → 若目标未选中先单选它（选中项本身不换选中）→ 调宿主
   ShowContextMenu（NativeCtxMenu 开走系统 IContextMenu，关走自绘菜单，含打开/打开方式/
   复制路径/定位/重命名/删除/属性等全部原生动作）。x/y 与 list.paint.input 的 ev.x/ev.y 同
   坐标系（画布局部 DIP；draw.content 页含 scrollY，宿主自行换算成屏幕坐标）。
   回包：{"文件ID":id,"行号":row,"选中数":n}；行不在当前结果里 = ERR_NOTFOUND。 */
typedef struct XjsFileMenuReq {
    unsigned int structSize;   /* = sizeof(XjsFileMenuReq) */
    int   fileId;              /* 引擎 FileId，必须属于当前结果 */
    float x, y;                /* 画布坐标（与 on_event 的 ev.x/ev.y 同一口径） */
    int   flags;               /* 保留，传 0 */
} XjsFileMenuReq;
#define XJS_API_WINDOW_FILE_MENU "window.fileMenu"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowFileMenu)(XjsPluginCtx*, XjsWindowToken window,
                                                    const XjsFileMenuReq* req, char* buf, int cap);

/* clipboard.files: 把该窗**当前选中集**按"复制/剪切文件"放上剪贴板 (CF_HDROP; 仅 UI 线程;
   2026-11-08 表尾追加)。语义 = 用户按 Ctrl+C / Ctrl+X: 同一条实现, 连剪切灰显与"这一批太多,
   操作会慢"的温馨提示都在里面。粘贴进资源管理器即复制/移动 —— 目标目录归用户, 宿主不代劳。
   cut 非 0 = 剪切。→ {"文件数":n}; n=0 = 没选中项, 什么都不写 (回 OK, 不是错误)。 */
#define XJS_API_CLIPBOARD_FILES "clipboard.files"
/* 本条会改剪贴板: 同 hosted.toggle, 不许两步取回 (跑两遍 = 第二遍对同一批文件重复操作)。 */
typedef int (XJS_PLUGIN_CALL *XjsApiClipboardFiles)(XjsPluginCtx*, XjsWindowToken window, int cut,
                                                    char* buf, int cap);

/* search.chainSet: 整条查询链**替换**置入 (2026-11-08 表尾追加; 仅 UI 线程; 免能力位)
   与 SearchSetText 的差别: 先摘掉链上**全部胶囊**再落词 —— 旧胶囊不存活, 每次调用 = 从零摆一条
   新链。外部 AI/脚本驱动的默认语义 (SearchSetText 是"往框里打字", 链上旧胶囊存活 —— 链上加什么
   就 AND 什么, 两次调用不同条件会 AND 成恒空)。chainUtf8 空串/NULL = 摘光胶囊+清框 (execute=1
   时按空词重搜 = 全库)。execute=0 只填不搜: 文字原样进框不切段, 下次编辑/搜索照常切段建胶囊。
   modeUtf8 同 SearchSetText (切该窗搜索模式)。窗口不存在 = ERR_NOTFOUND; 模式名非法 = ERR_ARG。 */
#define XJS_API_SEARCH_CHAIN_SET "search.chainSet"
typedef int (XJS_PLUGIN_CALL *XjsApiSearchChainSet)(XjsPluginCtx*, XjsWindowToken window,
                                                    const char* chainUtf8, const char* modeUtf8, int execute);

/* settings.window: 设置窗 (单例) 的开/切页/关/查 (2026-11-08 表尾追加; 仅 UI 线程; 免能力位)
   opUtf8: "open" = 打开或前置 (pageUtf8 非空 = 直达该分类页, 中文短名如 "外观"/"索引",
           未知名 = ERR_ARG; 空/NULL = 默认页) / "page" = 切到指定页 (没开 = 同 open) /
           "close" = 关闭 (没开 = OK 空操作) / "state" = 查现状, buf 回
           {"打开":bool,"页":"分类短名","下标":n} (没开 = {"打开":false})。
   设置**值**的读写走 settings.get/settings.set — 这里只管这扇窗本身。 */
#define XJS_API_SETTINGS_WINDOW "settings.window"
typedef int (XJS_PLUGIN_CALL *XjsApiSettingsWindow)(XjsPluginCtx*, const char* opUtf8,
                                                    const char* pageUtf8, char* buf, int cap);

/* settings.capture: 设置窗当前帧 PNG (2026-11-08 表尾追加; 仅 UI 线程; 只读)
   形状与 window.capture 完全一致 (两段式: buf=NULL/cap<=0 报所需大小); 隐藏/最小化临时亮一下
   抓完原样还原。设置窗没开 = ERR_NOTFOUND — 先 settings.window "open"。 */
#define XJS_API_SETTINGS_CAPTURE "settings.capture"
typedef int (XJS_PLUGIN_CALL *XjsApiSettingsCapture)(XjsPluginCtx*, int* wOut, int* hOut, char* buf, int cap);

/* window.snippet: 某窗某文件的内容搜索命中片段 (2026-11-08 表尾追加; 仅 UI 线程; 只读)
   引擎的片段回调不留存, 宿主按文件ID记在每窗一张表里 (上限见 XJS_SNIPPET_MAX) — 这条把表读给
   插件。fileId = 引擎文件ID (window.result 拿行时一并取)。该 ID 没有片段 (非内容搜索/没命中/
   未上屏过) = 回空对象 {}。 */
#define XJS_API_WINDOW_SNIPPET  "window.snippet"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowSnippet)(XjsPluginCtx*, XjsWindowToken window,
                                                   int fileId, char* buf, int cap);

/* ui.confirm: 弹宿主的模态询问框并**同步**拿到用户点了哪个按钮 (2026-11-08 表尾追加; 仅 UI 线程; 免能力位)
   语义 = "这件事要人点头才准做": 插件在执行不可逆动作 (删/改名/移动/打开可执行文件) 前自己调它拦一道,
   宿主只负责把问题摆给人看。落点 = XjsShowAskDialog (xjs_dialogs.cpp): 与删除确认/批量打开同一个自绘卡片,
   含钟罩虚化与自己的模态泵, 返回时就有结果。
   titleUtf8 / descUtf8 可 NULL (= 空); buttonsJson = [{"text":"删除","style":"danger"},{"text":"取消"}],
   style ∈ default|primary|danger (最多 4 个; 缺省/解析失败 = 单个"确定"), **0 号按钮 = 主动作**
   (打开即获键盘焦点, Enter 就是它) —— 所以危险动作请把危险钮放第一位, 别把"取消"放 0 号。
   返回: 1 = 用户点了按钮 (*pickOut = 下标, 0 起); 0 = 取消/Esc/点蒙层/失活 (*pickOut = -1); 负值 = 错误码。
   pickOut 可 NULL (只要"点没点主动作"时: 回 1 且 NULL = 点了 0 号钮)。
   **不要在宿主回调里套娃** (询问框/输入框/规则编辑框/面板事件里再调) —— 已有同步泵在跑 = 返回 0。
   插件文案自己给 (含按钮字样), 宿主不替你翻译; 也别把用户文件路径拼进 title (那是 desc 的活)。 */
#define XJS_API_UI_CONFIRM      "ui.confirm"
typedef int (XJS_PLUGIN_CALL *XjsApiUiConfirm)(XjsPluginCtx*, XjsWindowToken window,
                                               const char* titleUtf8, const char* descUtf8,
                                               const char* buttonsJson, int* pickOut);

/* nl.sentence: 把宿主的「@一句话:」拆句器公开给插件 (2026-11-09 表尾追加; **任意线程**; 免能力位)
 * ============================================================================
 * 输入 sentenceUtf8 = 一句人话, 或整段 `@一句话:句子` (前缀/全角冒号/外层引号由宿主剥, 插件不必自己剥)。
 * 输出 = 一份 UTF-8 JSON, 把「生成的胶囊 / 多重搜索 JSON / 错误信息」一次给全, 插件不必再问第二次。
 * 纯本地规则解析: 不碰任何窗口状态、不重绘、不弹 UI、不联网, 只依赖进程级只读词典与引擎字段闸 —
 * 因此**插件工作线程可直接同步调用** (这是名称式 API 里唯一一条任意线程的解析型 API, 与 config.get
 * 同一条闸门; 别用 UI 线程闸去拦它, 也别 PostMessage 回 UI 线程绕圈)。
 *  buf==NULL/cap==0 返回所需字节数 (不含 NUL), 否则返回实际写入字节数, 负值 = 错误码 (两步读)。
 *
 * 回包形状 (键为中文主键, 与其余 API 一致; 所有文字 UTF-8):
 * {
 *   "原句": "帮我找一下昨天的文件",        // 剥掉前缀后的句子
 *   "成功": true,                          // 整句全读懂 + 每个条件都成型 + 有可执行阶段
 *   "可查询": true,                        // 有至少一段可执行条件 (部分失败时仍为真, 别把它当"全对")
 *   "错误": { "有无":false, "种类":0, "名称":"没读懂", "文本":"", "说明":"" },
 *      // 种类 = XJS_AIERR_*: 0 没读懂 / 1 字段未开 / 2·3 索引无此列 / 4 时间还没到 / 5 路径不存在。
 *      // "文本" = 读不懂的那段原文或没开的那一档 (失败时即界面红字那一句), "说明" = 固定中文解释。
 *      // 有错误但 "可查询" 仍为真 = 半句话成立了, 插件可自行决定跑不跑; **读不懂一律不猜**。
 *   "胶囊": [ { "档":"修改时间", "值":"昨天", "显示":"修改时间:昨天", "人话形":"@修改时间:昨天",
 *               "执行词":"SELECT * FROM alltable WHERE ...", "模式":"SQL", "匹配目标":"",
 *               "排序字段":"", "排序升序":false, "字段未开启":false, "成型":true }, ... ],
 *      // "档" = 首别名 (hosted.toggle 的寻址词, 数据串); "显示" = 界面胶囊文字 (随界面语言变);
 *      // "人话形" = 塞回搜索框能长出同一颗胶囊的写法 (与 UI 历史记账同源); "执行词" = 提交给引擎的谓词;
 *      // "成型" 假 = 这颗是红字/字段没开, 不进多重搜索链。
 *   "阶段": [ {"搜索模式":"SQL","搜索词":"...","匹配目标":"…","排序字段":"…"} ],  // 已按执行优先级排好
 *   "多重搜索": "[{\"搜索模式\":\"SQL\",\"搜索词\":\"...\"}]",  // **字符串**: 原样喂
 *               xjs_result_Query(result, 该串, XJS_KEYWORD_MULTI=-2, NULL, FALSE) 即可, 别再序列化
 *   "查询类型": -2,
 *   "整链人话形": "@一句话:帮我找一下昨天的文件 @修改时间:昨天",  // 展示用; 回填语义以宿主切段判定为准
 *   "条件数": 2, "成型数": 2
 * }
 * 空链 ("可查询":false) = 这句一条能跑的条件都没有, 插件应回空结果并把 "错误" 交代给用户,
 * 不要改跑全库查询 —— 那等于把"没读懂"偷偷答成"所有文件"。
 */
#define XJS_API_NL_SENTENCE     "nl.sentence"
typedef int (XJS_PLUGIN_CALL *XjsApiNlSentence)(XjsPluginCtx*, const char* sentenceUtf8,
                                                char* buf, int cap);

/* plugins.setEnable: 启用/禁用指定插件 (2026-11-11 表尾追加; 仅 UI 线程; 写)
   idUtf8 = 插件标识 (= 目录名, plugins.list 拿); enable 非 0 = 启用, 0 = 禁用。幂等:
   已是目标态 = 成功空操作。启用 = 即时 LoadLibrary+Init (不需重启); 禁用 = 只关闸门
   (事件/标签/面板连锁清理, 不卸 DLL 不调 Shutdown), 禁用后来源集变化会触发各窗重搜。
   回包 UTF-8 JSON: {"ok":true,"标识":…,"名称":…,"启用":bool,"加载错误":""} — 启用失败
   (DllMain/Init 出错) 时 ok=false 并带 "加载错误" 原文, 注册表开关不写回。
   商城窗开着会自动重拉列表。注意: 禁用的可以是调用方自己 — 注册表与落盘照常完成, 但
   回包能否送达取决于目标插件的 OnDisabled 做了什么 (MCP 服务禁用自己 = 它的监听当场停,
   本次回包多半送不出去, 且重新启用也不会自动恢复监听, 要重启程序)。 */
#define XJS_API_PLUGINS_SETENABLE "plugins.setEnable"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginsSetEnable)(XjsPluginCtx*, const char* idUtf8,
                                                      int enable, char* buf, int cap);

/* plugins.config: 读**指定**插件的配置全集 (2026-11-11 表尾追加; 仅 UI 线程; 只读)
   与自插件 config.get 同一份底座 (清单默认值已合并; PC_SECRET 项回 DPAPI 解密后的明文 —
   调用方别把它转手往外部送)。idUtf8 = 目标插件标识。回包:
   {"标识":…,"名称":…,"配置":{…键值对, 值恒字符串形…}}。 */
#define XJS_API_PLUGINS_CONFIG  "plugins.config"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginsConfig)(XjsPluginCtx*, const char* idUtf8,
                                                   char* buf, int cap);

/* plugins.configSet: 批量写**指定**插件的配置 (2026-11-11 表尾追加; 仅 UI 线程; 写)
   kvJsonUtf8 = {"键":"值",…} (值一律字符串形; 目标插件的清单声明会逐键校验/归一)。
   **任一键不认识或值非法 = 整批拒绝** (一个都不落盘), 错误回执点名是哪个键。
   全过 = 一次原子落盘 + 给目标插件发 fnOnConfigChanged(keys) (插件没导出该回调就靠它
   自己惰性 config.get)。回包: {"ok":true,"标识":…,"已写":[…键…]}。 */
#define XJS_API_PLUGINS_CONFIG_SET "plugins.configSet"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginsConfigSet)(XjsPluginCtx*, const char* idUtf8,
                                                      const char* kvJsonUtf8, char* buf, int cap);

/* market.window: 插件商城窗 (单例) 的开/关/查 (2026-11-11 表尾追加; 仅 UI 线程)
   插件管理 UI 现役在商城窗 (设置窗无插件页), 这条是它的 settings.window 对应物:
   op = "open" (idUtf8 非空 = 直达该插件详情页, 等价用户点卡片; 空/NULL = 打开商城栅格)
      | "close" (没开 = 幂等空操作) | "state" (回 {"打开":bool,"详情插件":id或""})。
   未知 id = ERR_NOTFOUND。改配置**值**走 plugins.config/plugins.configSet, 这里只管这扇窗。 */
#define XJS_API_MARKET_WINDOW   "market.window"
typedef int (XJS_PLUGIN_CALL *XjsApiMarketWindow)(XjsPluginCtx*, const char* opUtf8,
                                                  const char* idUtf8, char* buf, int cap);

/* market.capture: 商城窗当前帧 PNG (2026-11-11 表尾追加; 仅 UI 线程; 只读)
   形状与 settings.capture 完全一致 (两段式; PrintWindow 后台抓帧不激活不抢焦点)。
   商城窗没开 = ERR_NOTFOUND — 先 market.window "open"。 */
#define XJS_API_MARKET_CAPTURE  "market.capture"
typedef int (XJS_PLUGIN_CALL *XjsApiMarketCapture)(XjsPluginCtx*, int* wOut, int* hOut, char* buf, int cap);

/* window.layout: 搜索窗此刻的界面几何 (2026-11-12 表尾追加; 仅 UI 线程; 只读)
   用途 = **截图/录像的隐私打码**: 插件要按列矩形把文件名、所在路径涂掉再交给外部,
   又不该自己猜行高与列位置 (猜错 = 遮了个寂寞, 反而以为打码了)。列位置与行高全部取自
   渲染同一套唯一入口 (XjsGetColumnRects / XjsRowsClipRect / XjsListRowHeight),
   所以"屏幕上画在哪"与"这里报的矩形"天然一致; 横向滚动/列拖动/换视图之后重新取一次即可
   —— 几何只在**这次调用那一刻**有效, 不要长期缓存。
   坐标一律「**窗口坐标 · 物理像素**」= 相对窗口左上角、含非客户区偏移, 与 window.capture /
   settings.capture 返回的位图逐像素对齐 (客户区偏移已经加进去, 调用方不必再问 ClientToScreen)。
   → {
     "窗口":{"宽":w,"高":h,"客户区偏移":[x,y],            // 抓帧位图尺寸 + 客户区在图里的位置
             "屏幕矩形":[l,t,r,b]},                        // 该窗此刻的屏幕坐标 (多窗时确认"遮的是不是这一扇")
     "视图":"dense|list|details|medium|large",         // 网格两档 (medium/large) 没有列几何
     "列表":{"区域":[l,t,r,b],                          // 列表区含表头, 已扣滚动条占用的带区
             "表头":[l,t,r,b],
             "行区":[l,t,r,b],                          // 行内容区 (表头之下), 打码最常用这块
             "行高":h,"首行":n,"亚行偏移":px},           // 行高含内容片段带; 首行+亚行偏移 = 滚动位置
     "列":[{"字段":"文件名","标题":"名称","矩形":[l,t,r,b]},…],   // **只含可见列**, 已裁到行区
     "搜索框":[l,t,r,b],"侧栏":[l,t,r,b],"预览":[l,t,r,b],"预览内容":[l,t,r,b],
     "状态栏":[l,t,r,b]                                  // 预览内容 = 预览面板标题栏下方 body (list.paint scope 3 画布)
   }
   零矩形 = 该块此刻不存在 (预览面板关着/侧栏收起/状态栏隐藏), 调用方跳过它即可。 */
#define XJS_API_WINDOW_LAYOUT   "window.layout"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowLayout)(XjsPluginCtx*, XjsWindowToken window, char* buf, int cap);

/* window.input: 向搜索窗**内部**注入一次界面事件 (2026-11-30 表尾追加; 仅 UI 线程; 写)
   用途 = MCP/自动化测试按用户偏好"走界面"验收, 不移动真实鼠标、不抢前台、不激活窗口:
   事件经 QApplication::sendEvent 直接送到该窗, 与真实鼠标键盘落到同一批处理函数。
   reqJsonUtf8 = {
     "op": "click"|"move"|"wheel"|"type"|"key",
     "x": n, "y": n,                  // click/move/wheel 用; 缺省坐标空间 = 客户区逻辑像素
     "space": "client"|"window",      // window = 与 window.layout 同一套物理窗口坐标 (跨 DPI 用)
     "delta": n,                      // wheel 纵向增量, 缺省 -120 (向下)
     "button": "left"|"right",        // click 缺省 left
     "double": true,                  // click 连发两次 (双击)
     "text": "...",                   // type: 逐字符变成 QKeyEvent 送进搜索框
     "key": "Return"|"Enter"|"Escape"|"Backspace"|"Tab"|"Space"|"Left"|...
   }
   → {"ok":true,"op":"click","x":…,"y":…} (命中/状态由调用方随后用 window.state / hosted.chain 读)
   窗口不存在/令牌失效 = ERR_NOTFOUND; 参数不认识/坐标越界 = ERR_ARG; 窗口隐藏/最小化 = ERR_STATE。
   **不是用户输入通道**: 插件不得拿它伪造点击/搜索来绕过用户意图; 只给测试与界面自检。 */
#define XJS_API_WINDOW_INPUT    "window.input"
typedef int (XJS_PLUGIN_CALL *XjsApiWindowInput)(XjsPluginCtx*, XjsWindowToken window,
                                                 const char* reqJsonUtf8, char* buf, int cap);

/* ui.menu: 当前活动菜单的结构化读取与直接操作 (MCP/自动化; 仅 UI 线程; 全局不绑窗口)
   覆盖全部宿主自绘菜单 (搜索窗右键/☰/模式/历史/筛选/列/胶囊/侧栏/消息条, 设置窗、商城窗、托盘等,
   不论所属窗口) 以及 Qt QMenu 原生弹层 (原生右键菜单回退菜单、插件自己的 QMenu)。
   无需截图识别、无需坐标点击: 按菜单项下标/标题路径定位，直接走真实激活回调。
   reqJsonUtf8 = {
     "op": "get"|"click"|"open"|"hover"|"close",   // 缺省 get; 中文别名 查/点击/展开/悬停/关闭 也收
     "path": [0, "子项标题", ...],   // 从根到目标的路径: 数字=当前可见行下标(含过滤后, 与快照 下标 一致),
                                     // 字符串=标题(精确→忽略大小写→唯一子串); 也收 "3/1" 文本路径
     "button": "row"|"edit"|"delete" // 仅 click: 行体 / 自定义模式行尾编辑 / 删除(首击只进确认态, 再击真删)
   }
   快照每次新增字段: 类型("自绘"|"Qt菜单"), 每行 可点/命令(id 非 0)/行内按钮{编辑,删除}/删除待确认/
   子菜单项(完整语义子树, 不必先展开); 打开的子菜单仍有 下级 几何。
   → get: {"ok":true,"菜单":{...}} (无活动菜单 "菜单":null)
   → click/open/hover: {"ok":true,"已点击"|"已展开"|"悬停":...,"菜单"?:{...}}; 失败 {"ok":false,"说明":"..."}
   → close: {"ok":true,"已关闭":true}; 当前没有菜单 "ok":false。
   自绘菜单操作不移动系统鼠标、不抢前台；Qt QMenu 直接 trigger 对应 QAction。 */
#define XJS_API_UI_MENU         "ui.menu"
typedef int (XJS_PLUGIN_CALL *XjsApiUiMenu)(XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap);

/* ui.virtualMouse: 宿主通用虚拟鼠标覆盖窗 (2026-12-27 表尾追加; 开启/关闭/移动/点击仅 UI 线程; 查询任意线程)
   宿主维护一个置顶、透明、点击穿透、不抢焦点的进程级小窗，画一枚虚拟鼠标指针，用于自动化演示/录制
   （真实系统指针不移动，也不会注入真实点击；实际点击请配合 window.input）。MCP 的截图与 GIF 会自动带上它。
   reqJsonUtf8 = {
     "op": "enable"|"disable"|"move"|"click"|"state"|"snapshot",  // 中文 开启/关闭/移动/点击/状态 也收
     "x": n, "y": n,              // 全局屏幕逻辑像素 (DIP); enable 可选初位置; move 必填终点; click 可选瞬移点
     "space": "screen"|"client"|"window", // 缺省 screen; client=相对 window 客户区; window=window.layout 物理坐标
     "window": 0,                 // 仅 space=client|window 时用; 缺省 0 = 主搜索窗
     "from_x": n, "from_y": n,    // 可选: move 的起点 (缺省取当前虚拟指针位置; 首次开启默认主屏中心)
     "duration_ms": n,            // 可选: 贝塞尔移动时长, 缺省按距离自动 220~900ms; 0=瞬移
     "cx1": n, "cy1": n, "cx2": n, "cy2": n, // 可选: 自定义三次贝塞尔两个控制点
     "button": "left"|"right",    // click 缺省 left (仅视觉脉冲颜色)
   }
   → 状态: {"ok":true,"开启":bool,"可见":bool,"x":…,"y":…,"移动中":bool,"点击中":bool,"剩余毫秒":n,
            "时长毫秒":n,"曲线":"bezier","起点":[x,y],"终点":[x,y],"控制点":[[x,y],[x,y]],"按钮":"left","等待毫秒":n}
   → snapshot (任意线程): 可见时带 "物理矩形":[x,y,w,h] (屏幕物理像素)、"宽","高","格式":"rgba8888"、"像素":base64；
     供录制线程按帧叠加, 调用方用完自行 alpha 合成。
   失败 {"ok":false,"说明":"..."}; 非 UI 线程调写操作 = ERR_STATE。同一时刻一个虚拟鼠标；最后开启它的插件被禁用/
   卸载时自动关闭。 */
#define XJS_API_UI_VIRTUAL_MOUSE "ui.virtualMouse"
typedef int (XJS_PLUGIN_CALL *XjsApiUiVirtualMouse)(XjsPluginCtx*, const char* reqJsonUtf8, char* buf, int cap);

/* pluginwindow.*: 插件自建顶层窗口 (manifest 类型 "app") 的 MCP 可观测/可注入面
   (2026-11-30 表尾追加; 仅 UI 线程; 列表只读, capture 只读, input 写测试)。
   插件侧用 插件/公共/xjs_plugin_window.h 的 xjsp::Window 建窗即自动登记 (窗口动态属性
   xjsPluginId / xjsPluginToken); token 由窗口基类签发, 形如 "插件id-指针-序号"。宿主按 QApplication::topLevelWidgets 扫描。
   宿主只按 token 找到目标插件, 再由目标插件自己的 XjsPlugin_OnPluginMessage 处理 capture/input/close,
   不再直接 grab/sendEvent/close 目标 QWidget。
   list reqJsonUtf8 = NULL 或 {"仅可见":true}; → {"windows":[{"token","plugin","title",
   "visible","minimized","maximized","topmost","x","y","w","h"}]}
   capture: tokenUtf8 + PNG 字节 (buf==NULL/cap==0 时只报所需字节数, 同"调用方缓冲"约定)
   input reqJsonUtf8 = {"token":"..","op":"click|move|wheel|type|key|dblclick",
                        "x":n,"y":n,"button":"left|right","delta":n,"text":"..","key":"Return"}
   → {"ok":true,"op":"click"} — 事件由插件发到自己的窗口,
   不移动系统鼠标、不抢前台。窗口已关 = ERR_NOTFOUND; 目标插件没实现窗口收信口 = ERR_STATE。 */
#define XJS_API_PLUGIN_WINDOWS  "pluginwindow.list"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginWindows)(XjsPluginCtx*, const char* reqJsonUtf8,
                                                   char* buf, int cap);
#define XJS_API_PLUGIN_CAPTURE  "pluginwindow.capture"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginWindowCapture)(XjsPluginCtx*, const char* tokenUtf8,
                                                         int* wOut, int* hOut, char* buf, int cap);
#define XJS_API_PLUGIN_INPUT    "pluginwindow.input"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginWindowInput)(XjsPluginCtx*, const char* reqJsonUtf8,
                                                       char* buf, int cap);
#define XJS_API_PLUGIN_OPEN     "pluginwindow.open"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginWindowOpen)(XjsPluginCtx*, XjsWindowToken window,
                                                      const char* reqJsonUtf8, char* buf, int cap);
#define XJS_API_PLUGIN_CLOSE    "pluginwindow.close"
typedef int (XJS_PLUGIN_CALL *XjsApiPluginWindowClose)(XjsPluginCtx*, const char* tokenUtf8,
                                                       char* buf, int cap);

/* list.paint: 列表区绘制扩展 (2026-12-24 表尾追加; 仅 UI 线程; 需能力位 "listPaint")
   宿主把绘制原语交给插件: 插件在回调里只调用 ops 画图, 宿主不解释"图表/统计"语义。

   回调时机 (恒 UI 线程, 在宿主列表绘制帧内 — 这是"回调禁在绘制帧内"契约的唯一例外):
     - scope = XJS_PAINT_SCOPE_ROW  : 每个可见行调一次, 画布 = 该行矩形 (DIP),
                                       RowIndex/RowFileId 给出该行身份; 宿主先画完内置行内容。
     - scope = XJS_PAINT_SCOPE_BLOCK: 整块图表视图 (宿主 ☰ 菜单「图表视图」开启) 时调一次,
                                       画布 = 列表区 (DIP), 宿主不画表头/行/选中;
                                       整块视图期间列表的点击/框选/右键/键盘行导航一律短路。
     - scope = XJS_PAINT_SCOPE_HEADER: 整块视图顶部原表头带 (画布 = 原列表表头矩形, DIP; 2026-12-24 表尾追加):
                                       仅绘制不收事件, 插件可在此放标题/摘要/提示文字; 返回 0 = 未画保持空白。
     - scope = XJS_PAINT_SCOPE_PREVIEW: 预览面板内容区 (画布 = 面板内标题栏下方 body, DIP; 2026-12-27 表尾追加):
                                       预览面板打开时每帧调用, 宿主先画好面板头/关闭钮/宽窄钮;
                                       任一插件返回非 0 = 接管 body, 宿主不再画内置预览内容; 全返回 0 = 原生预览。
                                       面板未打开/被 preview-panel 插件接管时不调用。只绘制, 不转发原始指针事件;
                                       通过 ops->Input/Control 声明的输入控件浮层照常可用。
     - scope = XJS_PAINT_SCOPE_SIDEBAR: 侧栏内容区 (画布 = 侧栏整条矩形, DIP; 2026-12-27 表尾追加):
                                       侧栏展开时每帧调用; 任一插件返回非 0 = 接管侧栏内容区, 宿主不再画内置分组;
                                       全返回 0 = 原生侧栏。只绘制, 控件浮层照常可用。
   回调契约: 只准调 ops; 禁止 IO / 等锁 / 调其它宿主 API / 重入; 必须快速返回 (只回放缓存)。
   返回非 0 = 本插件画了内容 (整块 scope 下宿主据此判定是否有内容; 0 = 没画, 回落正常列表)。

   几何坐标一律 DIP, 原点 = 画布左上角; 颜色 0xAARRGGBB。宿主 ops 内部按窗口缩放/DPI 落地。
   想刷新列表 (统计线程算完后) 用 XjsApiListPaint.Repaint。
   长任务等待/进度卡: 所有插件共用 插件/公共/xjs_progress_card.h 的
   xjs_plugin::DrawProgressCard(ops, paint, title, done, total, elapsedMs)（文案中性“任务”，
   有进度画百分比条、无进度画已等待秒数+滑动条；lua-chart 只是普通消费者，不是脚本专属）。

   ops (XjsPaintOps):
     Rect(paint,x,y,w,h,argb,radius,borderWidth)  borderWidth<=0 = 填充; >0 = 描边(width=线宽)
     Line(paint,x1,y1,x2,y2,argb,width)           线段
     Polyline(paint,xy,count,argb,width,closed)   xy = 2*count 个浮点 (x0,y0,x1,y1…); closed!=0 闭合
     Circle(paint,cx,cy,r,argb,borderWidth)       同上 (<=0 填充 / >0 描边)
     Pie(paint,cx,cy,r,startDeg,sweepDeg,argb)    扇区 (角度制, 逆时针)
     Text(paint,x,y,utf8,fontSlot,argb,align)     x 为对齐锚点 (left=左缘/center=中心/right=右缘),
                                                  y = 文字行顶; fontSlot = XJS_PAINT_FONT_*
     ClipPush/ClipPop                             裁剪栈 (save/restore + 交集裁剪)
     ThemeColor(paint,slot)                       语义色 → 当前窗口皮肤 ARGB (slot = XJS_PAINT_COLOR_*)
     Scope/Bounds/RowIndex/RowFileId              读上下文 (Bounds 回画布 DIP 宽高) */
#define XJS_API_LIST_PAINT      "list.paint"

enum {
    XJS_PAINT_SCOPE_BLOCK   = 0,  /* 整块图表视图 (画布 = 列表区) */
    XJS_PAINT_SCOPE_ROW     = 1,  /* 单个可见行 (画布 = 行矩形) */
    XJS_PAINT_SCOPE_HEADER  = 2,  /* 整块视图顶部表头带 (画布 = 原表头矩形, 只绘制不收事件) */
    XJS_PAINT_SCOPE_PREVIEW = 3,  /* 预览面板内容区 (画布 = 面板内标题栏下方 body, 详见下) */
    XJS_PAINT_SCOPE_SIDEBAR = 4   /* 侧栏内容区 (画布 = 侧栏整条, 详见下) */
};
enum {
    XJS_PAINT_FONT_TINY = 0,
    XJS_PAINT_FONT_DIM  = 1,
    XJS_PAINT_FONT_ROW  = 2
};
enum {
    XJS_PAINT_ALIGN_LEFT   = 0,
    XJS_PAINT_ALIGN_CENTER = 1,
    XJS_PAINT_ALIGN_RIGHT  = 2
};
enum {
    XJS_PAINT_COLOR_ACCENT = 0,
    XJS_PAINT_COLOR_ACCENT2,
    XJS_PAINT_COLOR_TEXT,
    XJS_PAINT_COLOR_TEXT_DIM,
    XJS_PAINT_COLOR_TEXT_FAINT,
    XJS_PAINT_COLOR_PANEL,
    XJS_PAINT_COLOR_PANEL2,
    XJS_PAINT_COLOR_BORDER,
    XJS_PAINT_COLOR_BORDER_STRONG,
    XJS_PAINT_COLOR_OK,
    XJS_PAINT_COLOR_ERR,
    XJS_PAINT_COLOR_WARN,
    XJS_PAINT_COLOR_HL,
    XJS_PAINT_COLOR_DRIVE_TRACK,
    XJS_PAINT_COLOR_BG1,
    XJS_PAINT_COLOR_BG2,
    XJS_PAINT_COLOR_ACCENT_SOFT,
    XJS_PAINT_COLOR_ZEBRA
};

typedef struct XjsPaintOps {
    unsigned int structSize;   /* = sizeof(XjsPaintOps) */
    void (XJS_PLUGIN_CALL *Rect)(void* paint, float x, float y, float w, float h,
                                 unsigned int argb, float radius, float borderWidth);
    void (XJS_PLUGIN_CALL *Line)(void* paint, float x1, float y1, float x2, float y2,
                                 unsigned int argb, float width);
    void (XJS_PLUGIN_CALL *Polyline)(void* paint, const float* xy, int count,
                                     unsigned int argb, float width, int closed);
    void (XJS_PLUGIN_CALL *Circle)(void* paint, float cx, float cy, float r,
                                   unsigned int argb, float borderWidth);
    void (XJS_PLUGIN_CALL *Pie)(void* paint, float cx, float cy, float r,
                                float startDeg, float sweepDeg, unsigned int argb);
    void (XJS_PLUGIN_CALL *Text)(void* paint, float x, float y, const char* utf8,
                                 int fontSlot, unsigned int argb, int align);
    void (XJS_PLUGIN_CALL *ClipPush)(void* paint, float x, float y, float w, float h);
    void (XJS_PLUGIN_CALL *ClipPop)(void* paint);
    unsigned int (XJS_PLUGIN_CALL *ThemeColor)(void* paint, int slot);
    int  (XJS_PLUGIN_CALL *Scope)(void* paint);
    void (XJS_PLUGIN_CALL *Bounds)(void* paint, float* w, float* h);
    int  (XJS_PLUGIN_CALL *RowIndex)(void* paint);
    int  (XJS_PLUGIN_CALL *RowFileId)(void* paint);
    /* 声明本帧一个宿主真实文本输入框 (画布 DIP 坐标; 宿主叠加带输入法/光标/选区/剪贴板的
       QLineEdit 样式控件在列表上方)。idUtf8 在同一 (window, scope, rowId) 内唯一;
       valueUtf8 = 声明值 (含空串): NULL = 脚本未声明 (仅首建默认, 之后保留用户输入);
                   非 NULL = 显式值, 在输入框非焦点时同步 (避免打断正在输入的文本与输入法);
       placeholderUtf8 可 NULL;
       flags: bit0 = 只读; bit1 = 无边框透明 (宿主不画框/底色, 由脚本自己 draw.rect 画外框)。
       本帧未再声明的输入框 -> 宿主隐藏 (文本/焦点状态保留, 再现时恢复)。 */
    void (XJS_PLUGIN_CALL *Input)(void* paint, const char* idUtf8, float x, float y, float w, float h,
                                  const char* valueUtf8, const char* placeholderUtf8, int flags);
    /* 声明整块自绘页 (scope=BLOCK) 的内容总高 (DIP, >0 才生效; 2026-12-24 表尾追加):
       超过视口高度 → 宿主在列表右侧出滚动条 (滚轮/拖动/翻页键), 绘制按 scrollY 平移并裁剪视口;
       脚本坐标 = 内容坐标 (原点 = 内容左上), 宿主不再做视口缩放适配; 指针事件坐标也按内容坐标给。
       不调用或传 0 = 旧行为 (整页按视口等比缩放, 无滚动条)。
       读当前滚动偏移: window.state「图表滚动」/ 事件 ev->scrollY / 滚动事件 XJS_LIST_INPUT_SCROLL。 */
    void (XJS_PLUGIN_CALL *SetContentHeight)(void* paint, float h);
    /* 声明一个宿主真实表单控件 (2026-12-24 四批表尾追加; 画布 DIP 坐标, 内容坐标自动按滚动换算与裁剪):
       kind = XJS_CONTROL_*; idUtf8 在同一 (window, scope, rowId) 内唯一;
       valueUtf8 = 当前值/初值 (NULL = 未声明: 仅首建默认, 之后以用户操作为准;
                   非 NULL = 显式值: 控件非焦点/下拉未展开时同步, 焦点中的控件不打断);
       labelUtf8 = 文本标签 (复选/单选/开关可空);
       optionsJsonUtf8 = 选项 JSON: select/radio = 字符串数组 ["A","B"];
                         slider/spin = {"min":0,"max":100,"step":1,"decimals":0} (可 NULL 用默认);
       flags: bit0 只读/不可改; bit1 无边框透明; bit2 禁用(灰显不响应);
              bit3 可输入 (select 变可编辑下拉框, 否则只能下拉选); bit4 横排 (radio 组)。
       用户操作派发 XJS_LIST_INPUT_CHANGE (带 id/value/index/checked); 本帧未声明 = 隐藏 (状态保留)。 */
    void (XJS_PLUGIN_CALL *Control)(void* paint, int kind, const char* idUtf8,
                                    float x, float y, float w, float h,
                                    const char* valueUtf8, const char* labelUtf8,
                                    const char* optionsJsonUtf8, int flags);
    /* 声明视口虚拟长页 (scope=BLOCK, 2026-12-26 表尾追加):
       h > 0 = 内容总高 (DIP, double, 支持数亿像素/百万行); 宿主据此出滚动条、夹紧并回传滚动偏移,
       但【不按 scrollY 平移绘制】—— 画布坐标始终是视口坐标 (原点 = 列表区左上), 脚本按
       view.scrollY / ev.scrollY 自行只画可见区, 避免大偏移 float 精度丢失。
       BLOCK 指针事件坐标同样保持视口坐标; 不可与 SetContentHeight 同帧混用 (后调用者生效)。 */
    void (XJS_PLUGIN_CALL *SetViewportHeight)(void* paint, double h);
    /* 绘制系统文件图标 (2026-12-26 表尾追加): fileId = 引擎文件 ID, (x, y) = 图标左上角 DIP,
       size = 宽高 DIP。宿主走引擎异步图标管线: 未就绪先出默认占位图标, 真实图标就绪后自动重绘。 */
    void (XJS_PLUGIN_CALL *Icon)(void* paint, int fileId, float x, float y, float size);
    /* 带命中高亮的文本 (2026-12-26 表尾追加): 与 Text 相同的位置/字号/对齐规则，但把 utf8 中出现的
       marksUtf8[0..markCount) 任一子串 (大小写不敏感、取最长不重叠) 用 hlArgb 前景色绘制；
       整串走同一个文本布局一次成图（不拆段，避免基线错位）；marksUtf8 = NULL / markCount<=0 等同 Text。 */
    void (XJS_PLUGIN_CALL *TextHl)(void* paint, float x, float y, const char* utf8,
                                   int fontSlot, unsigned int argb, int align,
                                   const char* const* marksUtf8, int markCount, unsigned int hlArgb);
} XjsPaintOps;

/* XjsPaintOps::Control 的控件类型 (2026-12-24 四批) */
enum {
    XJS_CONTROL_SELECT = 1,    /* 下拉选择框 (flags bit3 = 可输入/可编辑; 否则只能选) */
    XJS_CONTROL_CHECKBOX = 2,  /* 复选框 (value "1"/"0") */
    XJS_CONTROL_RADIO = 3,     /* 单选组 (options 数组; value = 选中项文本; bit4 = 横排) */
    XJS_CONTROL_TOGGLE = 4,    /* 开关 (value "1"/"0") */
    XJS_CONTROL_SLIDER = 5,    /* 滑块 (options 对象 min/max/step; value = 数值文本) */
    XJS_CONTROL_SPIN = 6       /* 数字框 (options 对象 min/max/step/decimals) */
};

typedef int (XJS_PLUGIN_CALL *XjsListPaintCb)(void* user, XjsWindowToken window,
                                              void* paint, const XjsPaintOps* ops);

typedef struct XjsApiListPaint {
    unsigned int structSize;   /* = sizeof(XjsApiListPaint) */
    /* 注册列表绘制回调; cb=NULL 注销。仅 UI 线程 (Init 里调)。 */
    int  (XJS_PLUGIN_CALL *SetCallback)(XjsPluginCtx*, XjsListPaintCb cb, void* user);
    /* 请求宿主重绘某窗列表 (仅 UI 线程; 回调/事件里可直接调, worker 线程经 ui.post 回来再调)。 */
    void (XJS_PLUGIN_CALL *Repaint)(XjsPluginCtx*, XjsWindowToken window);
} XjsApiListPaint;

/* list.paint.input: 列表自绘交互输入 (2026-12-24 表尾追加; 仅 UI 线程; 需能力位 "listPaint")
   宿主把列表区/行上的指针事件 + 输入框编辑事件转发给插件; 插件再喂给自己的脚本事件入口。
   事件在 UI 线程回调, 回调只做"投递到队列"(必须快速返回); 失败/窗口关闭直接不发。
   scope=BLOCK: 整块图表视图 (该区本就是自绘页): enter/leave/move/down/up/click/dblclick/
                right_down/right_up/right_click/wheel/scroll, 坐标 = 画布 DIP;
                声明了 SetContentHeight(>0) 的整页模式 = 内容坐标 (y 已加 scrollY, 见 scrollY/contentH 字段)。
   scope=ROW:   普通列表行: 不拦宿主默认行为 (选中/打开/右键照常), 旁路通知:
                enter/leave (跨行切换)、move、down/up/click/right_click/dblclick (行内坐标 DIP, 原点=行矩形左上)。
   scope=PREVIEW: 插件接管的预览面板内容区 (list.paint scope=PREVIEW 画出内容时): 该画布完全归插件,
                enter/leave/move/down/up/click/dblclick/right_down/right_up/right_click/wheel,
                坐标 = 预览内容画布 DIP (原点=标题栏下方 body 左上; 标题栏/关闭钮仍归宿主, 面板分隔条不转发);
                插件不再画内容 (原生预览恢复) 时宿主自动停止转发。
   输入框事件 (EDIT/SUBMIT/BLUR): scope/row/id/value 给出; 来自宿主叠加的真实输入控件。
   RESIZE: 列表行区尺寸变化 (窗口缩放/侧栏或预览显隐等), scope=BLOCK, 插件可重算布局重排。
   返回值忽略 (BLOCK 区宿主行为本就已短路; ROW 区不消费)。 */
#define XJS_API_LIST_PAINT_INPUT "list.paint.input"

enum {
    XJS_LIST_INPUT_ENTER = 0,
    XJS_LIST_INPUT_LEAVE,
    XJS_LIST_INPUT_MOVE,
    XJS_LIST_INPUT_DOWN,
    XJS_LIST_INPUT_UP,
    XJS_LIST_INPUT_CLICK,
    XJS_LIST_INPUT_DBLCLICK,
    XJS_LIST_INPUT_RIGHT_DOWN,
    XJS_LIST_INPUT_RIGHT_UP,
    XJS_LIST_INPUT_RIGHT_CLICK,
    XJS_LIST_INPUT_WHEEL,
    XJS_LIST_INPUT_EDIT,
    XJS_LIST_INPUT_SUBMIT,
    XJS_LIST_INPUT_BLUR,
    XJS_LIST_INPUT_SCROLL,  /* BLOCK 自绘页滚动偏移变了 (滚轮/拖动滚动条/翻页键; y=0, wheelDelta=本次增量 DIP, scrollY=新偏移) */
    XJS_LIST_INPUT_CHANGE,  /* 表单控件 (ops->Control) 用户改值: id/value/index/checked 给出 (2026-12-24 四批) */
    XJS_LIST_INPUT_RESIZE   /* 列表行区尺寸变化 (窗口缩放/侧栏/预览开关等; scope=BLOCK, 画布尺寸用 ops->Bounds 重读) */
};
enum {
    XJS_LIST_BUTTON_LEFT = 0,
    XJS_LIST_BUTTON_RIGHT = 1,
    XJS_LIST_BUTTON_MIDDLE = 2
};
enum {
    XJS_LIST_MOD_SHIFT = 1,
    XJS_LIST_MOD_CTRL  = 2,
    XJS_LIST_MOD_ALT   = 4,
    XJS_LIST_MOD_META  = 8
};

typedef struct XjsListInputEvent {
    int kind;              /* XJS_LIST_INPUT_* */
    int scope;             /* XJS_PAINT_SCOPE_BLOCK / XJS_PAINT_SCOPE_ROW / XJS_PAINT_SCOPE_PREVIEW */
    int rowIndex;          /* ROW: 显示行号; BLOCK: -1 */
    int rowFileId;         /* ROW: fileId (无效行 -1); BLOCK: -1 */
    float x, y;            /* 画布 DIP 坐标 (原点 = 画布左上角) */
    int button;            /* XJS_LIST_BUTTON_* */
    int wheelDelta;        /* WHEEL: Qt angleDelta().y() 同号 (120 一档) */
    int mods;              /* XJS_LIST_MOD_* 位或 */
    const char* inputIdUtf8;  /* EDIT/SUBMIT/BLUR: 输入框 id; 其余 NULL */
    const char* valueUtf8;    /* EDIT/SUBMIT/BLUR: 当前文本 UTF-8; 仅回调期间有效 */
    /* 2026-12-24 表尾追加: BLOCK 自绘页滚动信息 (ROW/普通列表 = 0)
       scrollY = 当前滚动偏移 DIP (内容坐标 y = 视口 y + scrollY; SCROLL 事件 = 滚动后的新偏移);
       contentH = 脚本声明的内容总高 DIP (0 = 未声明/不可滚动)。 */
    float scrollY;
    float contentH;
    /* 2026-12-24 四批表尾追加: Control 控件事件附带字段 (非 CHANGE 事件 index/checked = -1)
       index = select/radio 选项下标 (-1 不适用); checked = checkbox/toggle/radio 是否选中 (0/1)。 */
    int index;
    int checked;
} XjsListInputEvent;

typedef int (XJS_PLUGIN_CALL *XjsListInputCb)(void* user, XjsWindowToken window,
                                              const XjsListInputEvent* ev);

typedef struct XjsApiListPaintInput {
    unsigned int structSize;   /* = sizeof(XjsApiListPaintInput) */
    /* 注册交互事件回调; cb=NULL 注销 (宿主同时隐藏该窗全部输入框)。仅 UI 线程 (Init 里调)。 */
    int (XJS_PLUGIN_CALL *SetCallback)(XjsPluginCtx*, XjsListInputCb cb, void* user);
} XjsApiListPaintInput;

/* list.paint.view: 整块图表视图开关 (2026-12-24 表尾追加; 仅 UI 线程; 需能力位 "listPaint")
   与 ☰ 菜单「图表视图」同一开关 (每窗瞬态): 插件可把某窗切进/退出整块自绘视图
   (例如自绘搜索小程序页)。窗口不存在 = ERR_NOTFOUND。 */
#define XJS_API_LIST_PAINT_VIEW "list.paint.view"
typedef struct XjsApiListPaintView {
    unsigned int structSize;   /* = sizeof(XjsApiListPaintView) */
    int (XJS_PLUGIN_CALL *SetBlockMode)(XjsPluginCtx*, XjsWindowToken window, int on);   /* 0/1 */
    int (XJS_PLUGIN_CALL *GetBlockMode)(XjsPluginCtx*, XjsWindowToken window);           /* -1=无此窗, 0/1 */
} XjsApiListPaintView;

/* ==================== 插件导出面 ==================== */
/* 固定导出 (必须三个都有, 缺一拒载) */
extern "C" XJS_PLUGIN_EXPORT const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void);
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host);
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx);

/* 能力回调 (按 manifest capabilities 选实现; 宿主 GetProcAddress 探测, 缺失 = 该动态能力无效)。
   参数一律 UTF-8 + C 数值; 除注明返回值外全部 void。
   fileIds = 引擎 FileId 数组 (只在本次调用期间有效, 插件只读; 路径/名称/扩展名经
   xjs_db_GetPath/GetName 自取 — 宿主不传路径, 引擎数据就是事实源) */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnCommand(XjsPluginCtx*, const char* cmdIdUtf8,
                                                                          XjsWindowToken window,
                                                                          const int* fileIds, int count, int kind);
/* 动态菜单 (searchBoxMenu/fileContextMenu/sidebar/tagMenu 构建期调用):
   kindUtf8 = "fileCtx"|"searchBox"|"sidebar"|"tag";
   fileCtx 带 fileIds/count (input=NULL), searchBox 带 inputUtf8 (fileIds=NULL),
   sidebar (2026-10-26) 带 inputUtf8 = 被右键的侧栏项 标识 (fileIds=NULL) —— 宿主在该项上右键时
   同步询问, 返回的项就地弹出; 点击仍回既有 OnCommand(cmdId=项 标识), 与左键同一条派发路。
   tag (2026-10-27) 带 inputUtf8 = 被右键的那颗胶囊的 JSON 描述 (fileIds=NULL), 需要清单声明
   能力 "tagMenu" 才会被问到 (搜索框那颗往往是宿主内置档, 所以问的是**所有**声明该能力的插件,
   不只问归属插件):
     {"档":"一句话",     // 档首别名 = hosted.toggle 的 dim 参数、`@档:值` 的档名; 模式胶囊 = 空串
      "标识":"",         // 插件档的清单 标识 (内置档空) —— 拿它区分同插件的多档
      "插件":"",         // 归属插件 id (内置档空)
      "值":"昨天下载的视频",  // 这颗的值原样 (多值是 `|` 连写, 不是显示层的 `、`)
      "文本":"@一句话:昨天下载的视频",  // 这一颗的人话形 = 塞回搜索框能原样长出这颗的写法
      "查询":"",         // 这颗实际提交给引擎的那段 (一句话/模式胶囊不产条件 = 空串)
      "链":"@分类:视频 @一句话:昨天下载的视频"}  // 此刻整条链的人话形 (含框内尾词)
   键恒存在 (值可为空串); 读不懂 JSON 或返回 0 项 = 该处无插件菜单项。点击同样回 OnCommand(cmdId=项 标识)。
   返回菜单项 JSON [{"标识":"..","文字":"..","顺序":0},..] 写入 buf (声明式配置数据, 中文键,
   与 manifest "菜单" 项同构); 返回值同"调用方缓冲"约定; 无导出或返回 0 项 = 只用 manifest 静态菜单
   (sidebar 没有静态菜单, 返回 0 项 = 该项右键无菜单, 宿主照旧吞掉) */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_BuildMenu(XjsPluginCtx*, const char* kindUtf8,
                                                                          XjsWindowToken window,
                                                                          const int* fileIds, int count,
                                                                          const char* inputUtf8,
                                                                          char* buf, int cap);
/* 搜索模式接管 (无 template 的 searchModes): 返回 1 = 已接管 (本次搜索由插件负责), 0 = 不处理 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_OnSearchMode(XjsPluginCtx*, const char* modeIdUtf8,
                                                                             XjsWindowToken window,
                                                                             const char* inputUtf8);
/* 搜索输入拦截 (searchInputIntercept): 返回 1 = 拦截本次原生搜索 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_OnInput(XjsPluginCtx*, XjsWindowToken window,
                                                                        const char* inputUtf8);
/* 预览接管 (preview): fileId = 预览目标引擎文件ID (路径/名称自取); 返回 1 = 已接管 (将异步
   交付), 0 = 不处理 (宿主回落内置预览); 世代过期宿主只丢结果不再通知 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_OnPreview(XjsPluginCtx*, int requestId,
                                                                          XjsWindowToken window, int fileId);
/* 订阅事件派发 ( eventType = XJS_PLUGIN_EVT_* 之一; window = 所属窗口令牌 (进程级事件 = 0);
   result = 所属窗口的引擎结果对象, 即 xjs_result* 不透明句柄 — 直连引擎的插件直接当
   xjs_result* 用 (GetSelectedCount/CopySelectedFileId/xjs_db_GetPath… 自取全部数据),
   进程级事件 (SYNC/DBSTATE) 为 NULL。宿主不打包任何数据载荷) */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnEvent(XjsPluginCtx*, int eventType,
                                                                        XjsWindowToken window, void* result);
/* 面板接管事件 (preview-panel 能力; 仅 UI 线程, 绝不在 WM_PAINT 内 — 事件里只更新状态并
   交付位图, 渲染慢可回自己线程, 但交付字节必须是稳定快照) */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnPanelEvent(XjsPluginCtx*,
                                                                             XjsWindowToken window,
                                                                             const XjsPanelEvent* ev);
/* 插件间消息收信口 (2026-09-24, 可选导出; 宿主 GetProcAddress 探测, 缺失 = 收不到消息):
   其它插件经 msg.send / msg.broadcast 发来的消息在此到达 (恒 UI 线程)。
   fromIdUtf8 = 发送方插件 id (宿主填, 不可伪造); jsonUtf8 = 载荷 (UTF-8 ≤1MB, 内容双方自定)。
   返回值 = 写入 buf 的回复字节数 (调用方缓冲约定: buf==NULL/cap==0 = 只报所需长度;
   0 = 无回复, 负值 = 本插件向发送方报告的错误)。广播调用 buf=NULL (无回复语义)。
   契约: 不要在本回调里等自己的工作线程 (会卡住宿主 UI 线程) — 回缓存值, 或先受理再查询。 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_OnPluginMessage(XjsPluginCtx*,
                                                                                const char* fromIdUtf8,
                                                                                const char* jsonUtf8,
                                                                                char* buf, int cap);
/* 声明式配置被用户改动 (2026-10-12, 可选导出; 宿主 GetProcAddress 探测, 缺失 = 不通知,
   插件按需在用时现取 config.get): 用户在插件商城的详情页改好一项即同步回调 (恒 UI 线程)。
   keysJsonUtf8 = 本次改动的键名数组 ["键",…] (UTF-8)。
   契约: 回调里只准更新自己的快照/置脏, 不得阻塞 (等自己的工作线程 = 卡住宿主 UI 线程);
   值请现取 config.get (或按 keys 自己读存储), 宿主不在回调里塞值 —— 与 OnEvent 的
   "纯信号不打包载荷" 同口径。 */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnConfigChanged(XjsPluginCtx*,
                                                                                const char* keysJsonUtf8);
/* 动态配置行 (2026-12-27, 可选导出; 宿主 GetProcAddress 探测, 缺失 = 只用清单静态「配置」):
   插件可提供随运行状态变化的配置项 (例如脚本清单 / 脚本自带设置页); 宿主在商城详情页
   构建或刷新配置区时调用, 与清单「配置」数组同一套行模型 (类型/键/名称/说明/默认/选项/
   最小/最大/步进/行数/按钮文字/确认标题/确认文字/确认说明…), 追加在静态项之后。
   reqJsonUtf8 / 回包均为 UTF-8 JSON (恒 UI 线程, 不得阻塞或等待插件工作线程):
     ① 读取: in  {"动作":"读取"}
             out {"配置":[{…动态配置行…}], "值":{"键":"字符串值",…}}
     ② 设值: in  {"动作":"设值","键":"<动态行键>","值":"<字符串值>"}
             out {"成功":true} 或 {"成功":false,"错误":"<给用户看的原因>"}
   返回值 = 写入 buf 的 UTF-8 字节数; buf==NULL/cap==0 时只报所需长度; cap 不够返回所需长度
   (宿主扩大缓冲后重试); 负值 = 错误。动态按钮行仍走既有 OnCommand (标识/命令 = 按钮键)。 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_DynamicConfig(XjsPluginCtx*,
                                                                              const char* reqJsonUtf8,
                                                                              char* buf, int cap);
/* 托管标签请求 (2026-10-17, 可选导出; 宿主 GetProcAddress 探测; 能力 = 清单声明 "hostedSearch"):
   插件在清单 "托管标签" 数组里声明"我有哪些搜索框前缀标签", 宿主把它并进统一声明表 —— 于是
   @ 候选、胶囊显示、∨ 预设、切段识别对内置档 (`@文件名:`/`@修改时间:`) 与插件档一视同仁。
   触发语法 = 用户在框里打 `@别名:` (2026-10-17 用户口径"所有标签都必须 @ 开头"), 裸写 `别名:` 只是普通词。
   用户改了某颗胶囊的值, 宿主在此**同步**问插件两件事 (恒 UI 线程, reqJsonUtf8/回包均 UTF-8 JSON):
     ① 取值 (这颗胶囊该怎么搜):  in  {"请求":"取值","标识":"<清单里的 标识>","值":"<用户输入>"}
                                  out {"类型":"wildcard|regex|sql|lua","查询":"<搜索词/SQL>"}
        查询为空 / 返回负值 / 没导出本函数 = 这一档不成条件 → 胶囊**不参与查询并显示成红字**
        (与内置时间档"读不懂"同一条路), 用户继续打字即可。
     ② 候选 (∨ 预设清单):        in  {"请求":"候选","标识":"<标识>"}
                                  out {"可选输入":[{"类型":"输入值|分割线","值":..,"显示":..,"提示":..}]}
        清单里已经静态声明 "可选输入" 的档, 宿主不会再问②。
     声明字段 "历史输入" (缺省 true) = 是否允许宿主把用户在这颗胶囊里**打过的、当时确实查得出的值**
        记成该档的输入历史, 并在 ∨ 与 @ 候选尾部列出来; 写 false = 你的 "可选输入" 就是全部候选。
     声明字段 "缓存数据" (缺省 true) = 是否允许宿主**记住你本次回包的 类型/查询**。你的候选表反映的是
        当下状态 (例: 还开着的资源管理器窗口), 用户选过的值一旦从表里消失, 宿主就拿当初缓存的这份
        查询继续把那颗胶囊当条件用 (不变红字、不丢条件); 写 false = 宿主只信你当下的回答。
        (历史与缓存都由宿主统一存储在 xjs_config.json, 插件不参与; 用户清掉配置即消失)
     声明字段 "依赖字段" (可省) = 这一档要索引开启哪个可选字段才可用 (填引擎字段名, 如 "文件大小")。
        没开 = 打 `@` 不建胶囊、@ 候选里也不列, 并 toast 说去哪开 —— 与内置 大小/属性/评分/时间 同一条闸。
     声明字段 "等价档" (可省) = 本插件内"取值同一套语法、只是查的东西不同"的兄弟档的 标识 列表。
        列了 = 那几颗胶囊的候选浮层多一组「切换字段」, 点一行只换档、值一个字不动, 宿主会拿同一个值
        再问一次本回调的 ① (所以请让同一个值在兄弟档里都能解)。只认同插件内的标识, 写一个方向即可。
        (2026-10-18 把这两列从"只有宿主内置声明表能用"补齐给插件: 判定入口与内置档同一份, 界面零分支)
   返回值 = 写入 buf 的字节数 (调用方缓冲约定: buf==NULL/cap==0 = 只报所需长度; 0/负值 = 无结果)。
   契约: **本回调在用户每次改字的路径上, 绝不允许阻塞** (等自己的工作线程 = 卡住宿主 UI 线程) —
   只读插件自己已缓存的快照; 快照没就绪就回空, 宿主显示红字, 下一次变化会再问。 */
extern "C" XJS_PLUGIN_EXPORT int  XJS_PLUGIN_CALL XjsPlugin_OnTagRequest(XjsPluginCtx*,
                                                                             const char* reqJsonUtf8,
                                                                             char* buf, int cap);
/* 宿主即将退出 (引擎尚未销毁的最后通知; 之后 DLL 不卸载, 线程必须已在此前收尾) */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnHostGone(XjsPluginCtx*);
/* 本插件被用户禁用 (2026-10-27, 可选导出; 宿主 GetProcAddress 探测, 缺失 = 不通知):
   禁用不卸载不调 Shutdown (照源样式口径), 但此后你的全部宿主 API 都会 ERR_PERM —
   自建顶层窗口 (type:"app") 请在此收窗 (DestroyWindow), 线程可继续跑 (重启用不重跑 Init)。
   恒 UI 线程; 商城"卸载"也会先禁用再摘除 = 本回调同样先到。 */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnDisabled(XjsPluginCtx*);
/* 用户把文件/文件夹/文字**拖进**本插件的界面 (2026-10-28, 可选导出; 宿主 GetProcAddress 探测,
   缺失 = 本插件的界面一律不接受放置): 恒 UI 线程, 与 OnCommand 同级 (可弹 Toast/输入框, 不得阻塞)。
   kindUtf8    = "sidebar" (拖到本插件的侧栏分组上; 日后别的落口再加 kind 值, 认不出的 kind 直接 return)。
   targetUtf8  = 落点标识 —— 压在某个项上 = 该项 "标识"; 压在分组标题行上 = 该分组 "标识"
                 (与 BuildMenu kind="sidebar" 的 inputUtf8 同一套寻址, 按稳定标识而不是下标)。
   payloadJsonUtf8 = {"文件":["D:\\a","D:\\b.pdf"],"文本":"@分类:视频","标签":{…}} —— **三键恒在**,
                 值可空 (空数组 / 空串 / 空对象), 且至少有一样非空才会派发到你这儿:
                   "文件" 绝对路径数组 = 资源管理器拖来的, 或本程序列表拖出的 (同一来源不区分);
                   "文本" 原样文字 = 外部选中的文字拖进来, 或本程序搜索框里的胶囊被拖出 (那颗的人话形);
                   "标签" 一颗胶囊的描述 = **宿主用打字时同一份切段判据**把上面那段"文本"认成胶囊,
                            形状与 BuildMenu kind="tag" 的 inputUtf8 完全一致
                            ({"档","标识","插件","值","文本","查询","链"}); 认不出 (裸关键词) = 空对象。
                            —— 所以插件**不必自己解析 "@档:值" 语法**, 两条路同一个形状。
   宿主不解释语义也不代做取舍: 收不收、收几个、是文件还是目录还是关键词、要不要去重/落盘, 全归插件。
   放置可用性判定 = "本插件有没有导出本函数" (宿主据此决定拖拽时亮哪几组、给不给"可拖入"提示、
   没有导出的分组显示成不可放置), 所以**不需要**在回调里再回答"我收不收"。 */
extern "C" XJS_PLUGIN_EXPORT void XJS_PLUGIN_CALL XjsPlugin_OnDrop(XjsPluginCtx*, const char* kindUtf8,
                                                                      XjsWindowToken window,
                                                                      const char* targetUtf8,
                                                                      const char* payloadJsonUtf8);
/* 打开动作接管询问 (2026-10-28, 可选导出; 宿主 GetProcAddress 探测, 缺失 = 不参与接管):
   用户在本程序里"打开"一个索引项 (双击 / 回车 / 右键打开) 时, 宿主在执行打开**之前**按加载序逐个问,
   **首个返回非 0 的插件即视为已接管** —— 宿主就此不再打开 (降权/异步/打开后隐藏/评分加分全都不走)。
   window = 发起这一动作的窗口令牌 (插件据此只接管自己那扇窗的动作, 别处的打开照常执行);
   reqJsonUtf8 = {"路径":"..","FileId":n} —— FileId 可能 -1 (库外路径), 路径恒在且确实存在
   (宿主已做过存在性检查, 插件不必再判)。恒 UI 线程, 与 OnCommand 同级: 可弹 Toast, 不得阻塞。
   典型用途 = 锁定了外部文件对话框时, 把"打开这个文件"改写成"把这个路径交给对话框"。 */
extern "C" XJS_PLUGIN_EXPORT int XJS_PLUGIN_CALL XjsPlugin_OnOpenRequest(XjsPluginCtx*, XjsWindowToken window,
                                                                             const char* reqJsonUtf8);

#endif /* XJS_PLUGIN_SDK_H */

