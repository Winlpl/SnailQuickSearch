/*
 * ev_common.h — 「everything兼容服务」插件的公共底座
 *
 * 这个插件不是 SDK 客户端: 不复刻 该协议64.dll 的任何调用, 而是在本进程里
 * **站到服务端的那一侧** —— 建两只顶层窗: 服务窗 EVERYTHING_TASKBAR_NOTIFICATION
 * (接住第三方程序如 第三方文件管理器 内置集成发来的 WM_COPYDATA 查询与版本/状态查询),
 * 以及搜索窗代理 "EVERYTHING" (接 500-518 状态查询与 WM_COMMAND 菜单命令)。
 * 查询用本程序自己的索引跑一遍, 再按 该协议 IPC 的结果结构回包。
 *
 * 协议常量与结构体一律取自本目录 协议-SDK/ipc/everything_ipc.h (随附 SDK),
 * 本文件不另抄一份, 避免两处定义漂移。查询结果结构的成员语义见那个头的注释。
 *
 * 分工:
 *   ev_common.h     = 本文件 (工具函数 / 配置 / 请求形状 / 翻译接口)
 *   ev_translate.cpp= 该协议 查询语法 → 引擎 alltable SQL
 *   ev_service.cpp  = 窗口 / 线程 / IPC 收发 / 结果打包 / 插件导出面
 */
#ifndef EV_COMMON_H
#define EV_COMMON_H

#include <windows.h>
#include <string>
#include <vector>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <mutex>

/* 随附 SDK 的 IPC 协议头: 窗口类名 / 消息号 / QUERY / LIST / QUERY2 / LIST2 */
#include "Everything-SDK/ipc/everything_ipc.h"

/* 协议 1.5 命名管道 IPC3 的线上协议常量 (命令号/响应码/属性号/值类型) */
#include "ev_ipc3.h"

/* ==================== 常量 ==================== */

/* 对外申报的 该协议 版本档位 = 配置项「上报版本」, 见下面 EvReportedVersion。
   这四个宏是 1.4 档的取值 (第三方文件管理器 官方支持的那一档), 也是读不到配置时的回落。
   注意: 申报档位不是插件自身版本 (那个在 manifest.json 与 s_info)。 */
#define EV_VER_MAJOR 1
#define EV_VER_MINOR 4
#define EV_VER_REV   1
#define EV_VER_BUILD 1024

#define EV_WNDCLASS        EVERYTHING_IPC_WNDCLASSW                 /* L"EVERYTHING_TASKBAR_NOTIFICATION" */
#define EV_CLIENT_WNDCLASS EVERYTHING_IPC_SEARCH_CLIENT_WNDCLASSW  /* L"EVERYTHING" */
#define EV_CREATED_MSG     EVERYTHING_IPC_CREATEDW                 /* L"EVERYTHING_IPC_CREATED" */
#define EV_WM_IPC          EVERYTHING_WM_IPC                      /* WM_USER */

/* 1.5 新增的窗口消息号。随附 v2 SDK 头 (2021-03-23) 里没有这几个, 取自官方 ES 客户端
   (协议官方 SDK, 2026-10-31) src/everything_ipc.h —— 那是目前能拿到的最新一份窗口协议头。
   注意: 即使这份最新头里, EVERYTHING_IPC_QUERY2_REQUEST_TYPE_NAME 也**只有注释没有宏**,
   v3 SDK 又完全不涉及窗口消息, 所以那个位的值在公开 SDK 中取不到。本插件对未知高位
   一律裁掉并回填裁后的值 (官方 v2 客户端按回包值跳字段, 不会错位), 不猜位值。 */
#define EV_IPC_RESTART                    6
#define EV_IPC_SAVE_DB_NOW                413
#define EV_IPC_IS_FOLDER_SIDEBAR_SUBFOLDERS 519
#define EV_IPC_GET_LEFT_SIDEBAR_WIDE      520
#define EV_IPC_GET_RIGHT_SIDEBAR_WIDE     521
#define EV_IPC_SET_LEFT_SIDEBAR_WIDE      522
#define EV_IPC_SET_RIGHT_SIDEBAR_WIDE     523

/* 插件自己的内部消息: 工作线程把「命令行请求」编组回 UI 线程用 */
#define EV_WM_COMMANDLINE (WM_APP + 0x51)

/* QUERY2 的 request_flags 只认 SDK 定义的低 16 位; 高位一律裁掉, 免得回包里
   带着自己也写不出来的字段, 让客户端按未知位去偏移后面的数据。 */
#define EV_KNOWN_REQUEST_FLAGS 0x0000FFFFu

/* 单次查询的硬上限: 防止一次回包把跨进程 WM_COPYDATA 撑到几百 MB。
   配置里的「单次返回上限」只许往下调, 不许越过它。 */
static const int EV_HARD_MAX_ITEMS = 500000;
static const size_t EV_MAX_REPLY_BYTES = 128u * 1024u * 1024u;

/* ==================== 声明式配置 (config.get 的生效值) ==================== */
struct EvConfig {
    bool enabled       = true;    /* 「启用服务」= 假时服务窗仍在, 但一律不接查询 */
    int  maxItems      = 100000;  /* 「单次返回上限」 */
    int  timeoutMs     = 10000;   /* 「查询超时毫秒」 */
    bool excludeHidden = false;   /* 「排除系统与隐藏文件」(协议默认全给, 故默认关) */
    bool nameSortByRating = true; /* 「名称序改按评分」: 对方点名名称序时改按文件评分降序 (关=按文件名真排) */
    bool logQuery      = false;   /* 「记录查询日志」 */
    bool runHistory    = true;    /* 「记录运行次数」(插件自有账本, 不写引擎索引) */
    /* ---- 一句话搜索 (宿主 nl.sentence; 默认开) ---- */
    bool sentenceEnabled  = true;          /* 「启用一句话搜索」 */
    bool sentenceAtCjk    = true;          /* 「把 @中文 也当一句话」: 认 `@帮我找一下昨天的文件` */
    bool sentenceFallback = false;         /* 读不懂时回退普通 兼容语法翻译 (默认否 = 回空) */
    std::string sentencePrefix = "@一句话:";  /* 「一句话触发前缀」(UTF-8) */
    /* ---- 协议 1.5 (两条传输路线共用同一份口径) ---- */
    std::string reportVersion = "1.5";      /* 「上报版本」: 1.4 / 1.5 */
    bool pipeEnabled = true;                /* 「启用命名管道服务」(IPC3, 只有 1.5 客户端走这条) */
};

/* 对外申报的版本。窗口消息路线 (v1/v2 SDK) 与命名管道 IPC3 路线 (v3 SDK) 读同一份,
   免得出现"窗口说自己是 1.5、管道却连不上"这种比报 1.4 更糟的状态。
   1.5 档的 build 取 1.5a 那一档的申报值: 协议里没有"兼容层"这个版本位, 只能挑一个
   1.5 的档位报; 挑最低的 1.5.0 而不是最新 alpha, 免得对方按 build 号启用更新的能力。 */
struct EvVersion { DWORD major, minor, rev, build; };

inline EvVersion EvReportedVersion(const EvConfig& c) {
    if (c.reportVersion == "1.5") return { 1, 5, 0, 1423 };
    return { EV_VER_MAJOR, EV_VER_MINOR, EV_VER_REV, EV_VER_BUILD };
}

/* 命名管道查询的回包槽: 唯一工作线程把整条响应帧写进 bytes 再置 ready,
   管道线程等 ev 醒来取走。管道线程可能已超时放弃 (abandoned), 工作线程照样写完,
   槽由 shared_ptr 持有, 不会写到已释放的栈上。 */
struct EvPipeReply {
    std::mutex        mx;
    std::vector<BYTE> bytes;
    bool              ready     = false;
    bool              abandoned = false;
    HANDLE            ev        = NULL;   /* 自动复位事件, 由管道线程建/关 */
};

/* 一句话触发判定 EvSentenceTrigger 的定义在文件末尾 (要用到下面的编码/前缀工具) */

/* ==================== 命名管道 IPC3 的一次搜索 (协议 1.5 / v3 SDK) ====================
   与窗口消息路线共用同一条队列、同一个工作线程、同一个私有结果对象 —— 引擎查询必须
   串行, 两条路线各起一个线程去查同一个 g_res 会互相踩结果集。
   管道线程只负责阻塞 I/O: 把请求投进队列, 等 reply.ev, 取走编好的整条响应帧。 */
struct EvPipeProp { DWORD id = 0; DWORD flags = 0; };
struct EvPipeSort { DWORD id = 0; bool ascending = true; };

struct EvPipeSearch {
    DWORD                   flags = 0;         /* EV3_SEARCH_* (低 9 位与窗口路线同值) */
    /* 来的是哪条命令 (7 SEARCH / 22 GET_RESULTS / 23 SORT)。官方 SDK 的语义是三选一:
       只有 7 允许重新搜索, 22 明确"不再搜索也不再排序", 23 只重排上次那批。
       记下来才能看出对方滚动一次列表我们是不是又跑了一遍全库。 */
    DWORD                   cmd = 7;
    unsigned long long      viewportOffset = 0;
    unsigned long long      viewportCount  = 0;
    std::vector<EvPipeProp> props;             /* 请求的属性列, 顺序 = item 里的字段顺序 */
    std::vector<EvPipeSort> sorts;             /* 请求的排序, 空 = 沿用引擎默认序 */
    EvPipeReply             reply;
};

/* ==================== 一次查询请求 (窗口过程深拷贝后进队) ==================== */
struct EvRequest {
    unsigned long long seq = 0;
    /* 入队时刻 (EvPerfNow, 与下面的分段耗时同一把尺): 工作线程取走时减一下就是
       「排队等待」—— 对方一次连发多条时, 卡顿感多半来自排队而不是单条搜索本身。 */
    double tickEnqueue = 0;
    int  version      = 1;        /* 1 = QUERY(A/W) / 2 = QUERY2(A/W) */
    bool wide         = true;     /* 结果用 WCHAR 还是 CHAR */
    bool commandLine  = false;    /* COPYDATA_COMMAND_LINE_UTF8: 打开本程序搜索窗 */
    DWORD flags       = 0;        /* EVERYTHING_IPC_MATCH* */
    DWORD offset      = 0;
    DWORD maxResults  = EVERYTHING_IPC_ALLRESULTS;
    DWORD requestFlags= 0;        /* v2 的 EVERYTHING_IPC_QUERY2_REQUEST_* */
    DWORD sortType    = EVERYTHING_IPC_SORT_NAME_ASCENDING;
    DWORD replyId     = 0;
    HWND  replyHwnd   = NULL;
    std::wstring text;            /* 查询串 / 命令行文本, 一律 UTF-16 */
    /* 入队那一刻的搜索窗状态快照 (WM_COMMAND 改的是后续查询, 不回改已入队的) */
    DWORD clientFlags  = 0;       /* EVERYTHING_IPC_MATCH* 开关 */
    DWORD clientFilter = 0;       /* EVERYTHING_IPC_FILTER_* */
    DWORD clientSort   = EVERYTHING_IPC_SORT_NAME_ASCENDING;
    /* 非空 = 这一条来自命名管道 (IPC3), 回包写进 pipe->reply 而不是发 WM_COPYDATA。
       replyHwnd 恒为 NULL, 所以"同一回复窗新查询顶掉旧的"那条判据对它不适用。 */
    std::shared_ptr<EvPipeSearch> pipe;
};

/* ==================== 引擎字段可用性 ====================
   7 个可选列要在首次遍历建表前注册; 没注册的列在 SQL 里可能根本不存在。
   翻译条件/排序前先看这张表, 用不了的列不写进 SQL (否则整条查询编译失败)。 */
struct EvFields {
    bool size   = false;
    bool create = false;
    bool modify = false;
    bool access = false;
    bool attrs  = false;
    bool rating = false;   /* 「文件评分」—— 名称序改按评分排时的前置条件 */
};

/* ==================== 排序档 → 引擎排序字段 (唯一事实源) ====================
   执行侧 (RunEngineCore 的 SetSortField) 与两条状态查询 (窗口 IS_FAST_SORT /
   管道 IS_PROPERTY_FAST_SORT) 共用这两张表, 别在各处各写一份 —— 状态查询说"能排"
   而执行侧不排, 就是客户端弹"未启用快速排序"或"看着排了其实没排"的根源。

   口径: 引擎 SetSortField 能排的档都排 (单键), 不挂 ORDER BY、不做"文件夹优先"前置
   (引擎排序数组只有一个键, 两键表达不了)。名称档另有「名称序改按评分」三态处置,
   收口在 RunEngineCore; 表里名称仍映射到「文件名」, 因为评分字段没开时要回落到它。

   field = 依赖的可选索引字段: 0=恒可用, 1=大小, 2=创建, 3=修改, 4=访问, 5=属性。
   没开时这一档排不了: 状态查询回 0、执行侧不动引擎序 (宁可少排, 不假装排了)。
   表里没有的档 = 引擎没有对应排序字段 (运行次数/最近变更/文件列表名/各种长度列),
   一律不排。多键排序只认第一键 (引擎单键), 其余键忽略。 */
struct EvSortFieldDef { const char* engineField; int field; };

/* 该协议 SORT_* 编号成对出现 (奇=升序, 偶=降序), 表里只列升序号, 方向由奇偶推。 */
inline const EvSortFieldDef* EvSortFieldOf(DWORD sortId) {
    static const EvSortFieldDef kDefs[] = {
        { "文件名",   0 },   /* 1/2  NAME */
        { "文件路径", 0 },   /* 3/4  PATH */
        { "文件大小", 1 },   /* 5/6  SIZE */
        { "扩展名",   0 },   /* 7/8  EXTENSION */
        { "文件类型", 0 },   /* 9/10 TYPE_NAME */
        { "创建时间", 2 },   /* 11/12 DATE_CREATED */
        { "修改时间", 3 },   /* 13/14 DATE_MODIFIED */
        { "文件属性", 5 },   /* 15/16 ATTRIBUTES */
        { NULL,       0 },   /* 17/18 FILE_LIST_FILENAME (引擎无此列) */
        { NULL,       0 },   /* 19/20 RUN_COUNT */
        { NULL,       0 },   /* 21/22 DATE_RECENTLY_CHANGED */
        { "访问时间", 4 },   /* 23/24 DATE_ACCESSED */
        { NULL,       0 },   /* 25/26 DATE_RUN */
    };
    if (sortId < EVERYTHING_IPC_SORT_NAME_ASCENDING ||
        sortId > EVERYTHING_IPC_SORT_DATE_RUN_DESCENDING) return NULL;
    const size_t k = (size_t)(sortId - EVERYTHING_IPC_SORT_NAME_ASCENDING) / 2;
    const EvSortFieldDef& d = kDefs[k];
    return d.engineField ? &d : NULL;
}

/* IPC3 属性号 → 引擎排序字段; 认不出/排不了回 NULL。 */
inline const EvSortFieldDef* EvPipeSortFieldOf(DWORD propId) {
    static const struct { DWORD id; EvSortFieldDef def; } kDefs[] = {
        { EV3_PROP_NAME,                    { "文件名",     0 } },
        { EV3_PROP_PATH,                    { "父路径",     0 } },
        { EV3_PROP_SIZE,                    { "文件大小",   1 } },
        { EV3_PROP_EXTENSION,               { "扩展名",     0 } },
        { EV3_PROP_TYPE,                    { "文件类型",   0 } },
        { EV3_PROP_DATE_MODIFIED,           { "修改时间",   3 } },
        { EV3_PROP_DATE_CREATED,            { "创建时间",   2 } },
        { EV3_PROP_DATE_ACCESSED,           { "访问时间",   4 } },
        { EV3_PROP_ATTRIBUTES,              { "文件属性",   5 } },
        { EV3_PROP_FULL_PATH,               { "文件路径",   0 } },
        { EV3_PROP_STEM,                    { "主文件名",   0 } },
        { EV3_PROP_PARENT_NAME,             { "父名称",     0 } },
        { EV3_PROP_PARENT_PATH,             { "父路径",     0 } },
        { EV3_PROP_ROOT_NAME,               { "根目录",     0 } },
        { EV3_PROP_FOLDER_DEPTH,            { "层数",       0 } },
        { EV3_PROP_CHILD_FOLDER_COUNT,      { "直接子目录数", 0 } },
        { EV3_PROP_CHILD_FILE_COUNT,        { "直接子文件数", 0 } },
        { EV3_PROP_DESCENDANT_COUNT,        { "子树条目数", 0 } },
        { EV3_PROP_DESCENDANT_FOLDER_COUNT, { "子树目录数", 0 } },
        { EV3_PROP_DESCENDANT_FILE_COUNT,   { "子树文件数", 0 } },
    };
    for (const auto& e : kDefs) if (e.id == propId) return &e.def;
    return NULL;
}

/* 这一档现在能不能排: 有引擎字段且依赖的索引字段已开。 */
inline bool EvSortFieldUsable(const EvSortFieldDef* d, const EvFields& f) {
    if (!d) return false;
    switch (d->field) {
        case 1: return f.size;
        case 2: return f.create;
        case 3: return f.modify;
        case 4: return f.access;
        case 5: return f.attrs;
        default: return true;
    }
}

/* 协议里没有「未排序/引擎原序」也没有「评分」这个排序号: 排不成或排的是评分时,
   LIST2.sort_type 写这个占位值 (不代表实际顺序, 见 说明.md 限制 16);
   真按某个有协议号的档排成了, 回包写那个档的真实编号。 */
static const DWORD EV_REPLY_SORT = EVERYTHING_IPC_SORT_NAME_ASCENDING;

/* ==================== IPC3 属性表 (唯一事实源) ====================
   两件事共用这一张表, 别在各处各写一份:
     ① FIND_PROPERTY_FROM_NAME / GET_PROPERTY_CANONICAL_NAME 的规范列名
     ② GET_PROPERTY_TYPE 与搜索结果里每个属性的值类型 (决定 item 里占几字节)
   field 0=恒可用, 1=大小, 2=创建, 3=修改, 4=访问, 5=属性 —— IS_PROPERTY_INDEXED 用它
   如实回答"这一列有没有数据"。排序映射在上面的 EvPipeSortFieldOf, 不在这张表里。
   值本身怎么取见 ev_pipe.cpp 的 EncodeProperty —— 那是逐属性的取数逻辑, 不是协议常量。
   表里没有的属性号 = 本插件不支持, 请求带着它就整条回 404, **不静默丢列**
   (丢一列 = item 里后面所有列往前挪, 与 LIST2 漏位是同一种错位事故)。 */
struct EvPipePropDef {
    DWORD       id;
    const char* canonical;   /* IPC3 规范列名 (官方客户端按它找属性号) */
    int         valueType;   /* EV3_VTYPE_* */
    int         field;       /* 依赖的可选索引字段 */
};

inline const EvPipePropDef* EvPipePropDefs(size_t* count) {
    static const EvPipePropDef kDefs[] = {
        { EV3_PROP_NAME,                    "Name",                     EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_PATH,                    "Path",                     EV3_VTYPE_PSTRING_FOLDER_REFERENCE,   0 },
        { EV3_PROP_SIZE,                    "Size",                     EV3_VTYPE_UINT64,                     1 },
        { EV3_PROP_EXTENSION,               "Extension",                EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_TYPE,                    "Type",                     EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_DATE_MODIFIED,           "Date Modified",            EV3_VTYPE_UINT64,                     3 },
        { EV3_PROP_DATE_CREATED,            "Date Created",             EV3_VTYPE_UINT64,                     2 },
        { EV3_PROP_DATE_ACCESSED,           "Date Accessed",            EV3_VTYPE_UINT64,                     4 },
        { EV3_PROP_ATTRIBUTES,              "Attributes",               EV3_VTYPE_DWORD,                      5 },
        { EV3_PROP_DATE_RECENTLY_CHANGED,   "Date Recently Changed",    EV3_VTYPE_UINT64,                     0 },
        { EV3_PROP_RUN_COUNT,               "Run Count",                EV3_VTYPE_DWORD,                      0 },
        { EV3_PROP_DATE_RUN,                "Date Run",                 EV3_VTYPE_UINT64,                     0 },
        { EV3_PROP_FILE_LIST_NAME,          "File List Name",           EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_NAME_LENGTH,             "Name Length",              EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_FULL_PATH_LENGTH,        "Full Path Length",         EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_NAME_UTF8_LENGTH,        "Name UTF-8 Length in UTF-8 Bytes", EV3_VTYPE_SIZE_T,             0 },
        { EV3_PROP_FULL_PATH_UTF8_LENGTH,   "Full Path Length in UTF-8 Bytes",  EV3_VTYPE_SIZE_T,             0 },
        { EV3_PROP_CHILD_COUNT,             "Child Count",              EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_CHILD_FOLDER_COUNT,      "Child Folder Count",       EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_CHILD_FILE_COUNT,        "Child File Count",         EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_FOLDER_DEPTH,            "Folder Depth",             EV3_VTYPE_SIZE_T,                     0 },
        /* 240 的规范列名就叫 Filename, 语义是**完整路径** (官方 GetResultFullPathName 读它)。 */
        { EV3_PROP_FULL_PATH,               "Filename",                 EV3_VTYPE_PSTRING_FILE_OR_FOLDER_REF, 0 },
        { EV3_PROP_STEM,                    "Stem",                     EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_PARENT_NAME,             "Parent Name",              EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
        { EV3_PROP_DESCENDANT_COUNT,        "Descendant Count",         EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_DESCENDANT_FOLDER_COUNT, "Descendant Folder Count",  EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_DESCENDANT_FILE_COUNT,   "Descendant File Count",    EV3_VTYPE_SIZE_T,                     0 },
        { EV3_PROP_PARENT_PATH,             "Parent Path",              EV3_VTYPE_PSTRING_FOLDER_REFERENCE,   0 },
        { EV3_PROP_ROOT_NAME,               "Root Name",                EV3_VTYPE_PSTRING_STRING_REFERENCE,   0 },
    };
    if (count) *count = sizeof(kDefs) / sizeof(kDefs[0]);
    return kDefs;
}

/* 按属性号查定义; 认不出回 NULL。整张表只有上面那一份, 查找/遍历都走这里。 */
inline const EvPipePropDef* EvPipePropDefOf(DWORD id) {
    size_t n = 0;
    const EvPipePropDef* d = EvPipePropDefs(&n);
    for (size_t i = 0; i < n; ++i) if (d[i].id == id) return &d[i];
    return NULL;
}

/* ==================== 翻译输入 ==================== */
struct EvTranslateCtx {
    EvConfig cfg;
    DWORD ipcFlags  = 0;   /* 查询自带 search_flags | 搜索窗维护的开关 */
    DWORD filter    = EVERYTHING_IPC_FILTER_EVERYTHING;
    EvFields fields;
};

/* ==================== 原生匹配段 ====================
   引擎的原生档 (通配符 / 正则) 比 SQL 逐行比较快 4-6 倍 (462 万行实测: 14-17ms vs 85-104ms),
   所以**名称/路径的文本条件一律翻成一条原生正则段**, 由它说话; SQL 段只留
   「不是文本的条件」(大小/时间/属性/分类/取反…)。链尾不带条件时是透传 (448 → 448, 21ms),
   就不多挂一段。
   代价如实写进说明.md: 命中口径 = 引擎原生档 (认拼音与首拼, 与 该协议的"仅子串"不完全一样)。 */
struct EvNativeStage {
    std::string mode;      /* "通配符" (名称/路径的文本条件) | "正则" (`regex:` 与全局 regex 档) */
    std::string word;      /* 原样交给引擎的词 (UTF-8)。正则档已自带 (?i)/(?-i) 前缀 */
    std::string target;    /* "" = 自动(按完整文件名) | "路径" */
};

/* ==================== 翻译结果 ====================
   本插件不改结果顺序: 没有 ORDER BY、不改引擎排序字段, 也不做"文件夹优先"前置。
   翻译只负责把 兼容语法翻成筛选条件, 顺序 = 引擎返回什么就是什么。 */
struct EvSql {
    std::string sql;        /* "SELECT * FROM alltable WHERE ..." */
    /* 文本条件的原生段。非空 = 这些条件已经从 sql 里挪到这里, 提交时拼成多重搜索链:
       [原生段…] + [SQL: 剩下的条件]。带 `|` 的表达式不走这条路 (链是逐段 AND,
       表达不了析取), 那些退回单段 SQL + 下面的 preFilter。 */
    std::vector<EvNativeStage> native;
    /* SQL 段除了文本条件以外还剩不剩东西: 假 = sql 恒等于 "SELECT * FROM alltable",
       链尾那一段就不挂 (实测空条件的 SQL 段是透传, 多挂一段没意义)。 */
    bool onlyAll = false;
    /* 预筛段 (只给走单段 SQL 的那条路用): 从表达式里攒出的"必含字面片段"拼成一条正则,
       先收窄再把整条 SQL 原样精筛 —— 结果集仍由 SQL 说话, 预筛段只许"多给不许少给"
       (见 ev_translate.cpp 的片段代数)。空 = 攒不出可靠片段, 直接单段 SQL。 */
    std::string preFilter;
    std::vector<std::wstring> terms;  /* 高亮标记要用的字面片段 */
    bool        ok = false; /* 假 = 读不懂, 服务回空结果, 绝不猜 */
    std::string skipped;    /* 被忽略的片段 (分号分隔), 只进日志 */
};

/* 把 该协议 查询语法翻成引擎 SQL。所有输入打包进 ctx, 函数本身纯计算。 */
EvSql EvTranslate(const std::wstring& query, const EvTranslateCtx& ctx);

/* 前置声明: 定义在下面「多重搜索链的 JSON 拼装」一节 (同一个头文件里, 顺序只为让
   上面的 EvBuildSubmit 能直接用) */
inline std::string EvJsonEsc(const std::string& s);

/* ==================== 提交文本的拼装 (唯一入口) ====================
   翻译结果有三条提交路线, 插件执行侧与离线夹具 (`test/trans_test.exe`) 都必须走这一个函数,
   否则"打印出来的"和"真正提交的"会慢慢对不上:
     ① 有原生段 → 多重搜索链 `[文本段…] + [SQL 段]`; SQL 段只在**还有别的条件**时才挂
        (实测链尾不带条件时是透传: 上一段 448 条 → 还是 448 条, 21ms, 多挂没意义)。
        文本条件由原生段说话, 拿的是引擎原生档的速度 (462 万行实测 14-22ms vs SQL 档 85-104ms)。
     ② 只有预筛段 (带 `|` 的表达式走不到 ①) → 链 `[正则预筛] + [整条 SQL 精筛]`,
        结果集仍由 SQL 说话, 预筛段只许多给不许少给。
     ③ 其余 → 单条 SQL。
   回 true = 走的是多重搜索链 (keywordType 用 XJS_KEYWORD_MULTI); false = 单条 SQL。
   一句话档不经过这里: 它的链由宿主 `nl.sentence` 直接给出。 */
/* 一条 EvSql 的**段对象** (逗号分隔, 不带最外层方括号): EvBuildSubmit 与「触发壳前的
   语法限定段拼进一句话链头」共用这一个拼装点, 别在两处各写一份 (键名/转义会漂)。 */
inline void EvChainStagesOf(const EvSql& s, std::string* out) {
    std::string r;
    for (const EvNativeStage& ns : s.native) {
        if (!r.empty()) r += ",";
        r += "{\"搜索模式\":\"" + ns.mode + "\",\"搜索词\":\"" + EvJsonEsc(ns.word) + "\"";
        if (!ns.target.empty()) r += ",\"匹配目标\":\"" + EvJsonEsc(ns.target) + "\"";
        r += "}";
    }
    if (!s.native.empty()) {
        if (!s.onlyAll)
            r += ",{\"搜索模式\":\"SQL\",\"搜索词\":\"" + EvJsonEsc(s.sql) + "\"}";
    } else if (!s.preFilter.empty()) {
        r += "{\"搜索模式\":\"正则\",\"搜索词\":\"" + EvJsonEsc(s.preFilter) + "\"}";
        r += ",{\"搜索模式\":\"SQL\",\"搜索词\":\"" + EvJsonEsc(s.sql) + "\"}";
    } else if (!s.onlyAll) {
        r += "{\"搜索模式\":\"SQL\",\"搜索词\":\"" + EvJsonEsc(s.sql) + "\"}";
    }
    *out = r;
}

inline bool EvBuildSubmit(const EvSql& s, std::string* out) {
    if (!s.native.empty() || !s.preFilter.empty()) {
        std::string stages;
        EvChainStagesOf(s, &stages);
        *out = "[" + stages + "]";
        return true;
    }
    *out = s.sql;
    return false;
}

/* ==================== 分段耗时 ====================
   对方反馈"卡"时, 光看端到端数字分不出卡在排队、引擎搜索还是回包打包 —— 这三段的
   修法是相反的 (排队=合并请求, 引擎=少扫/少排, 打包=少逐行现取)。所以每条请求都把
   已经跑过的那几段写进诊断。
   用 QPC 不用 GetTickCount64: 后者粒度约 15ms, 量不出打包这类几毫秒的段落。 */

inline double EvPerfNow() {
    static const LARGE_INTEGER kFreq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)kFreq.QuadPart;
}

inline std::string EvMs(double v) {
    char b[32];
    snprintf(b, sizeof(b), "%.1f", v);
    return b;
}

/* 局部对象, 析构时一次性落笔 —— 早退分支也能留下已跑过的那几段。 */
struct EvStages {
    std::string  parts;
    double       last   = 0;
    int          engineMs = -1;    /* 引擎自报的搜索耗时; <0 = 没跑到搜索 */
    std::string* diag   = NULL;

    explicit EvStages(const EvRequest& req, std::string* d) : last(EvPerfNow()), diag(d) {
        const double wait = req.tickEnqueue ? (last - (double)req.tickEnqueue) : 0.0;
        parts = "耗时(ms): 排队=" + EvMs(wait);
    }
    void Mark(const char* name) {
        const double now = EvPerfNow();
        parts += std::string(" + ") + name + "=" + EvMs(now - last);
        last = now;
    }
    ~EvStages() {
        if (engineMs >= 0) parts += " (引擎自报搜索=" + std::to_string(engineMs) + ")";
        if (diag) *diag += parts + "\n";
    }
};

/* ==================== 文本工具 ==================== */

inline std::wstring EvUtf8ToUtf16(const char* s, int bytes = -1) {
    std::wstring out;
    if (!s) return out;
    const int n = (bytes < 0)
        ? MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0)
        : MultiByteToWideChar(CP_UTF8, 0, s, bytes, NULL, 0);
    if (n <= 0) return out;
    out.resize((size_t)n);
    if (bytes < 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], n);
    else           MultiByteToWideChar(CP_UTF8, 0, s, bytes, &out[0], n);
    /* bytes 给定的形态不带结尾 NUL, 上面的 resize 正好是实际字符数 */
    if (bytes < 0 && !out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

inline std::wstring EvAnsiToUtf16(const char* s, int bytes = -1) {
    std::wstring out;
    if (!s) return out;
    const int n = (bytes < 0)
        ? MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0)
        : MultiByteToWideChar(CP_ACP, 0, s, bytes, NULL, 0);
    if (n <= 0) return out;
    out.resize((size_t)n);
    if (bytes < 0) MultiByteToWideChar(CP_ACP, 0, s, -1, &out[0], n);
    else           MultiByteToWideChar(CP_ACP, 0, s, bytes, &out[0], n);
    if (bytes < 0 && !out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

inline std::string EvUtf16ToUtf8(const std::wstring& w) {
    std::string out;
    if (w.empty()) return out;
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return out;
    out.resize((size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, NULL, NULL);
    return out;
}

inline std::string EvUtf16ToAnsi(const std::wstring& w) {
    std::string out;
    if (w.empty()) return out;
    const int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return out;
    out.resize((size_t)n);
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), &out[0], n, NULL, NULL);
    return out;
}

/* 折 ASCII 大小写 (路径/函数名识别用; 非 ASCII 原样留着) */
inline std::wstring EvLower(const std::wstring& s) {
    std::wstring r = s;
    for (wchar_t& c : r) {
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    }
    return r;
}

/* 正斜杠 → 反斜杠: 索引里存的恒是 `\`, 而 该协议 那边 `C:/x` 与 `C:\x` 等价。
   只用在"路径型"模式上 (文件名里不可能有 `/`, 所以替换永远安全)。 */
inline std::wstring EvNormalizeSeps(const std::wstring& s) {
    std::wstring r = s;
    for (wchar_t& c : r) {
        if (c == L'/') c = L'\\';
    }
    return r;
}

inline bool EvStartsWith(const std::wstring& s, const wchar_t* prefix) {
    const size_t n = wcslen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        wchar_t a = s[i], b = prefix[i];
        if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
        if (b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
        if (a != b) return false;
    }
    return true;
}

/* ==================== SQL 字面量 ==================== */

/* 普通字符串字面量: 只防单引号 (引擎 SQL 里反斜杠不是字符串转义符) */
inline std::string EvSqlLiteral(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 8);
    for (char c : s) {
        r += c;
        if (c == '\'') r += '\'';
    }
    return r;
}

/* LIKE/ILIKE 模式: 反斜杠必须写双, 字面 %/_ 要转义, 单引号照样翻倍。
   withWildcards = 真时把 该协议的 * / ? 换成 % / _ 。 */
inline std::string EvSqlLike(const std::string& s, bool withWildcards) {
    std::string r;
    r.reserve(s.size() * 2 + 8);
    for (char c : s) {
        if (c == '\\')      { r += "\\\\"; continue; }
        if (c == '\'')      { r += "''";   continue; }
        if (c == '%')       { r += "\\%";  continue; }
        if (c == '_')       { r += "\\_";  continue; }
        if (withWildcards && c == '*') { r += '%';  continue; }
        if (withWildcards && c == '?') { r += '_';  continue; }
        r += c;
    }
    return r;
}

/* 正则字面量: 引擎的 SQL 词法层把 `\` 当转义符吃一个, 所以要写双 `\\`
   才能把一个 `\` 原样交给 PCRE2 (宿主 XjsSqlEscapeW 对正则档也是这个口径)。
   单引号照旧翻倍。例: 正则 `\[0-9]` → SQL 字面量 `\\[0-9]`。 */
/* 正则串进 SQL 字面量时**只转义单引号, 不动反斜杠**。
   引擎把 `~` / `~*` 后面的字符串原样交给 PCRE2, 不做 SQL 字符串的反斜杠解码;
   一旦把 `\.` 写成 `\\.`, PCRE2 看到的就是"字面反斜杠 + 任意字符", 于是
   `regex:^a.*\.exe$` 一条都不中 (实测: 单反斜杠 1117 条 / 双反斜杠 0 条)。
   注意与 EvSqlLike 分开: LIKE 那边反斜杠是转义符, 该双写。 */
inline std::string EvSqlRegex(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\'') { r += "''"; continue; }
        r += c;
    }
    return r;
}

/* ==================== 多重搜索链的 JSON 拼装 ====================
   引擎的 keywordType=-2 收的是 JSON 数组文本, 中文键原样、值按 UTF-8。
   这里只做**写出**所需的最小转义: 双引号、反斜杠、控制字符。中文不转 \u ——
   转了引擎照样认, 但排查时肉眼看不出提交的到底是什么串 (诊断里会原样打出来)。 */
inline std::string EvJsonEsc(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { r += '\\'; r += (char)c; continue; }
        if (c < 0x20) {
            char b[8];
            snprintf(b, sizeof(b), "\\u%04X", c);
            r += b;
            continue;
        }
        r += (char)c;
    }
    return r;
}

/* ==================== 极简 JSON 取值 ====================
   config.get 回的是 {"键":"值",…}, 值恒为不含控制字符的短字符串。
   只做读取, 不实现完整 JSON; 认不出的键 = 返回 false, 由调用方用默认值。 */
inline bool EvJsonString(const std::string& json, const char* key, std::string* out) {
    if (!out || !key) return false;
    const std::string pat = "\"" + std::string(key) + "\"";
    const size_t k = json.find(pat);
    if (k == std::string::npos) return false;
    size_t p = json.find(':', k + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    if (p >= json.size() || json[p] != '"') return false;
    ++p;
    std::string v;
    while (p < json.size() && json[p] != '"') {
        if (json[p] == '\\' && p + 1 < json.size()) {
            ++p;
            switch (json[p]) {
                case 'n': v += '\n'; break;
                case 't': v += '\t'; break;
                case 'r': v += '\r'; break;
                default:  v += json[p]; break;
            }
            ++p;
        } else {
            v += json[p++];
        }
    }
    *out = v;
    return true;
}

inline bool EvJsonBool(const std::string& json, const char* key, bool def) {
    std::string v;
    if (!EvJsonString(json, key, &v)) return def;
    return v == "1" || v == "true" || v == "True" || v == "TRUE";
}

inline int EvJsonInt(const std::string& json, const char* key, int def) {
    std::string v;
    if (!EvJsonString(json, key, &v) || v.empty()) return def;
    char* end = NULL;
    const long n = strtol(v.c_str(), &end, 10);
    if (!end || *end != '\0' || n <= 0) return def;
    return (int)n;
}

/* settings.get 回的 JSON 里既有字符串也有裸布尔/数字, 取原始值文本 */
inline bool EvJsonRaw(const std::string& json, const char* key, std::string* out) {
    if (!out || !key) return false;
    const std::string pat = "\"" + std::string(key) + "\"";
    const size_t k = json.find(pat);
    if (k == std::string::npos) return false;
    size_t p = json.find(':', k + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    std::string v;
    const bool quoted = (p < json.size() && json[p] == '"');
    if (quoted) ++p;
    while (p < json.size()) {
        const char c = json[p];
        if (quoted && c == '"') break;
        if (!quoted && (c == ',' || c == '}' || c == ']')) break;
        if (quoted && c == '\\' && p + 1 < json.size()) { v += c; v += json[p + 1]; p += 2; continue; }
        v += c;
        ++p;
    }
    *out = v;
    return !v.empty();
}

inline bool EvJsonBoolRaw(const std::string& json, const char* key, bool def) {
    std::string v;
    if (!EvJsonRaw(json, key, &v)) return def;
    return v == "true" || v == "1" || v == "True" || v == "TRUE";
}

/* 父目录列去掉尾部分隔符。引擎的 xjs_db_GetParentDirectory 会带一个尾 `\`
   (实测 Path = "C:\tempsyms\"), 而 该协议的 PATH 列**不带** —— 官方 v2 客户端
   组合完整路径时自己插分隔符 (`path` + `\` + `name`), 我们带尾杠就会给出
   "C:\tempsyms\\user32.dll" 这种双分隔符路径, 对方按字符串比对/去重就错。
   盘符根例外: "C:\" 收成 "C:"，与本插件 RootDir / SQL ParentPath 的取值口径一致,
   且 "C:" + "\" + name 仍是正确的完整路径。 */
inline std::wstring EvTrimSep(const std::wstring& s) {
    std::wstring r = s;
    while (r.size() > 2 && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    if (r.size() == 3 && r[1] == L':' && (r[2] == L'\\' || r[2] == L'/')) r.resize(2);
    return r;
}

/* 目录行的属性位补正 (两条传输路线共用): Windows 对目录恒带 FILE_ATTRIBUTE_DIRECTORY,
   而索引只在**文件**行存属性字母、目录行是空串 (实测 kernel32.dll 这类目录行 Fattr = "")。
   照原样回 0, 对方 (第三方文件管理器的图标/列、工具栏客户端的类型列) 就把我们的目录
   当普通文件画。IsDir 是引擎的现成判定, 用它补这一位不是猜。 */
inline DWORD EvAttrsOf(DWORD raw, bool isDir) {
    return isDir ? (raw | FILE_ATTRIBUTE_DIRECTORY) : raw;
}

/* 当前 Unix 毫秒 (运行次数账本/日期回包用; 与引擎时间字段同纪元) */
inline long long EvNowUnixMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (long long)(t / 10000ULL) - 11644473600000LL;
}

/* ASCII 不区分大小写的等长比较 (高亮定位用; 非 ASCII 逐码点原样比) */
inline bool EvEqNoCase(const std::wstring& a, size_t pos, const std::wstring& b) {
    if (pos + b.size() > a.size()) return false;
    for (size_t i = 0; i < b.size(); ++i) {
        wchar_t x = a[pos + i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = (wchar_t)(x - L'A' + L'a');
        if (y >= L'A' && y <= L'Z') y = (wchar_t)(y - L'A' + L'a');
        if (x != y) return false;
    }
    return true;
}

/* ==================== 一句话触发判定 (见 EvConfig 上方的说明) ====================
   对方发来的查询串里, 哪些交给宿主的 @一句话 拆句器? 三条路, 命中即把「剥掉触发壳后的纯句子」
   交给 nl.sentence (宿主自己也认 `@一句话:` 前缀, 但这里统一剥好, 免得 `@帮我找…` 那种形态
   把 `@` 一起喂进去被拆句器当成字面量):
     ① 配置前缀 (默认 `@一句话:`, 用户可在设置页改成 `@` 等);
     ② 内置同族变体 `@一句话：` / `@一句话:` / `@一句话` (全角冒号 / 没打冒号);
     ③ 开关开时, `@` 后紧跟非 ASCII 字符 = 一句中文 (`@帮我找一下昨天的文件`)。
   触发位置 = 查询开头**或词边界** (前面是空白或组收括号 `>` `)`): 第三方文件管理器会把目录
   限定 `<"D:\目录"> ` 拼在查询最前面, 一句话写在限定后面 —— 旧版只认第 0 位, 这种形状
   整条被当成 兼容语法, `@一句话:…` 成了字面词, 一条都搜不到。命中时 *before =
   触发壳前面的查询 (空 = 没有限定), *sentence = 纯句子 (一句话必须写在查询末尾, 触发壳
   吃掉其后整段)。兼容语法本身没有以 `@` 开头的函数, 这条判据不会吃掉正常的
   关键词查询。 */
inline bool EvSentenceTrigger(const std::wstring& q, const EvConfig& cfg,
                              std::wstring* sentence, std::wstring* before) {
    if (sentence) sentence->clear();
    if (before) before->clear();
    if (!cfg.sentenceEnabled || q.empty()) return false;
    auto hit = [&](size_t start, size_t skip) {
        if (sentence) *sentence = q.substr(skip);
        if (before) *before = q.substr(0, start);
        return true;
    };
    auto boundary = [&](size_t pos) {
        if (pos == 0) return true;
        const wchar_t p = q[pos - 1];
        return p == L' ' || p == L'\t' || p == L'\r' || p == L'\n' || p == L'>' || p == L')';
    };
    auto findFrom = [&](const std::wstring& pat) -> size_t {
        for (size_t pos = q.find(pat); pos != std::wstring::npos; pos = q.find(pat, pos + 1)) {
            if (boundary(pos)) return pos;
        }
        return std::wstring::npos;
    };
    const std::wstring pref = EvUtf8ToUtf16(cfg.sentencePrefix.c_str());
    if (!pref.empty() && q.size() >= pref.size()) {
        const size_t pos = findFrom(pref);
        if (pos != std::wstring::npos) return hit(pos, pos + pref.size());
    }
    static const wchar_t* const kVars[] = { L"@一句话：", L"@一句话:", L"@一句话", NULL };
    for (const wchar_t* const* p = kVars; *p; ++p) {
        const std::wstring v(*p);
        const size_t pos = findFrom(v);
        if (pos != std::wstring::npos) return hit(pos, pos + v.size());
    }
    if (cfg.sentenceAtCjk) {
        for (size_t pos = q.find(L'@'); pos != std::wstring::npos && pos + 1 < q.size();
             pos = q.find(L'@', pos + 1)) {
            if (boundary(pos) && (unsigned)q[pos + 1] >= 0x80) return hit(pos, pos + 1);
        }
    }
    return false;
}

#endif /* EV_COMMON_H */
