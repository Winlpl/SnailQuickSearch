/*
 * ev_internal.h — 两条传输路线之间的内部接缝
 *
 * 插件对外有两种 IPC:
 *   A. 窗口消息 (协议 1.4 / 1.5 都认, v1/v2 SDK)  → ev_service.cpp 的两只顶层窗
 *   B. 命名管道 IPC3 (只有 协议 1.5, v3 SDK)      → ev_pipe.cpp
 *
 * 但**引擎查询只有一份**: 同一个私有结果对象 g_res 必须串行使用, 两条路线各起一个线程
 * 去查它会互相踩结果集。所以 B 路线的搜索也投进 A 路线那条队列, 由唯一工作线程调
 * QueryCore 跑引擎, 再按各自的协议打包。翻译/拆句/超时/诊断/名称序处置全部共用
 * (其余排序不执行 —— 顺序就是引擎返回序)。
 *
 * 这个头只声明接缝, 不放实现; 两边都在自己的 .cpp 里。
 */
#ifndef EV_INTERNAL_H
#define EV_INTERNAL_H

#include "ev_common.h"

/* 只为接缝前的这一个指针声明用; 真正的类型在 xunjieso.h (同一份 typedef, C++ 允许重复) */
struct xjs_engine;
typedef struct xjs_engine xjs_engine;

namespace ev {

/* 一次引擎查询的产物。ok=false 时 total/ids 无意义, failReason 说明卡在哪一步。 */
struct CoreResult {
    bool             ok = false;
    bool             viaSentence = false;   /* 走了宿主 @一句话 拆句器 + 多重搜索链 */
    EvSql            sql;
    std::string      fullSql;               /* 实际提交给引擎的 SQL 或多重搜索链 */
    int              total = 0;             /* 命中总数 (不受单次上限影响) */
    int              dirCount = -1;         /* 其中的文件夹数; -1 = 拿不到 (诊断里说明), 0 = 确实没有 */
    std::vector<int> ids;                   /* 本段文件 ID, 已按 offset/上限裁好 */
    DWORD            offset = 0;
    DWORD            replySort = EV_REPLY_SORT;  /* 窗口路线回包排序号: 真排成了写那个档, 否则占位 */
    std::vector<EvPipeSort> pipeSorts;           /* 管道路线回包排序数组: 实际排成的那一键, 没排则空 */
    std::string      failReason;
};

/* ---- ev_service.cpp 提供 (宿主/引擎/队列/账本的事实源) ---- */
xjs_engine* Engine();
EvConfig  Config();
EvFields  IndexFields();
EvVersion Version();
bool      DbLoaded();
bool      ServiceOn();          /* 插件启用闸: 关着时两条路线都不接查询 */
bool      ServiceAllowed();     /* 同上, 但被禁用过会再探一次宿主启用闸 (禁用后重新启用没有 OnEnabled 回调) */
void      Log(int level, const std::string& s);
void      NoteError(const std::wstring& w);
void      Enqueue(EvRequest&& req);
void      QueryCore(const EvRequest& req, const EvConfig& cfg, CoreResult* out, std::string* diag);
void      DiagDump(const std::string& text);   /* 覆盖写 %TEMP%\everything-bridge-diag.txt */
unsigned long long ToFileTime(long long unixMs);
std::wstring Highlight(const std::wstring& text, const std::vector<std::wstring>& terms);
bool      RunHistoryOn();
DWORD     RunGet(const std::wstring& fullPath);
unsigned long long RunLastMs(const std::wstring& fullPath);   /* 账本里的"最近一次改动"毫秒, 0 = 没记 */
void      RunSet(const std::wstring& fullPath, DWORD count);
DWORD     RunInc(const std::wstring& fullPath);

/* ---- ev_pipe.cpp 提供 ---- */
void PipeStart();
void PipeStop();
/* 闸门变了 (禁用/启用、「启用命名管道服务」改了) 只叫醒接收线程重新判定,
   不 join 线程 —— 线程一旦被 join, 宿主重跑不到 Init, 管道就永久没了。 */
void PipeRecheck();
/* 工作线程上调: 跑 QueryCore 再把 IPC3 响应帧写进 req.pipe->reply */
void PipeServeQuery(const EvRequest& req);
std::wstring PipeStatusText();

}  /* namespace ev */

#endif /* EV_INTERNAL_H */