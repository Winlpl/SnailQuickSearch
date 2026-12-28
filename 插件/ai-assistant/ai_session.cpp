/*
 * ai_session.cpp — 会话层: 会话池 / 发送入口 / 流泵 (UI 抽取增量 → Web 增量同步) /
 * 消息窗口。会话状态全在 AiSess (一窗一份); 界面归原生 Qt 面板 (ai_panel_qt.cpp)。
 */
#include "ai_assistant.h"
#include "ai_panel_qt.h"
#ifndef _WIN32
#include <QCoreApplication>
#include <QObject>
#endif

HWND g_msgwnd = NULL;    /* 消息窗口: 工作线程 PostMessage 回 UI 线程泵 (渲染不进工作线程) */

AiSess g_sess[8];

AiSess* SessByTok(XjsWindowToken tok) {
    for (auto& s : g_sess) if (s.inUse && s.tok == tok) return &s;
    return NULL;
}
AiSess* SessFree() {
    for (auto& s : g_sess) if (!s.inUse) return &s;
    return NULL;
}

/* ---- 皮肤 (GetSkinJsonOf 按会话所属窗取; 打开会话时 / 皮肤事件后) ---- */
void SessLoadSkinOf(AiSess* s) {
    s->skinOk = false;
    if (!g_host) return;
    char buf[1024];
    int n = HOST_PANEL_OK ? g_host->GetSkinJsonOf(g_ctx, s->tok, buf, (int)sizeof(buf) - 1)
                          : g_host->GetSkinJson(g_ctx, buf, (int)sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    Jv v = JsonParseW(W8(buf));
    if (v.t != 5) return;
    s->cBg = HexCol(v.S(L"bg1", L"#14171f"));
    s->cPanel = HexCol(v.S(L"panel", L"#1b2030"));
    s->cText = HexCol(v.S(L"text", L"#e8eaf0"));
    s->cDim = HexCol(v.S(L"dim", L"#9aa3b5"));
    s->cAccent = HexCol(v.S(L"accent", L"#4f7cff"));
    s->cLine = HexCol(v.S(L"line", L"#2a3040"));
    s->skinOk = true;
}

std::vector<AiJob*> s_orphans;   /* 会话已关而流未完的作业 (泵里清扫 join) */

/* 会话份 msgs 条数上限 (与落库 AI_MSG_MAX 同口径, 从头部整轮裁): 内存不裁 = 长会话无界增长,
   且落库裁 200 后重开面板视图与关面板前不一致 */
void SessTrimMsgs(std::vector<AiMsg>& msgs) {
    if (msgs.size() <= AI_MSG_MAX) return;
    size_t cut = msgs.size() - AI_MSG_MAX;
    while (cut < msgs.size() && msgs[cut].role != 0) cut++;   /* 对齐轮边界 (整轮保留/整轮裁掉) */
    if (cut >= msgs.size()) { msgs.clear(); return; }
    msgs.erase(msgs.begin(), msgs.begin() + cut);
}

void AbortSend(AiSess* s) {
    if (!s->job) return;
    /* Qt Network 请求由工作线程的事件循环每 50ms 轮询 abort 后调用 reply->abort()，
     * UI 线程只置标志，不再跨线程操作句柄 */
    InterlockedExchange(&s->job->abort, 1);
}

/* 发送中换会话 (new/load/del 当前/clearHist) 的作业摘除: 移交孤儿表 (泵清扫 join+delete,
 * 不触碰会话)。让在跑作业照常走到泵收尾分支 = 把旧作业残段/检查点/样本缓存抄进目标会话
 * 并落盘 (收尾分支不知道会话已换; SessClose 同款口径) */
void SessDetachJob(AiSess* s) {
    if (!s->job) return;
    AbortSend(s);
    s_orphans.push_back(s->job);
    s->job = NULL;
    s->sending = false;   /* 作业已移交, 会话不停留发送态 (复位点口径同 SessClose) */
}

void SessSaveConv(AiSess* s) {
    if (s->msgs.empty()) return;
    s->curId = HistUpsert(s->curId, s->msgs);
}

void SessOpen(AiSess* s, XjsWindowToken tok, long long serial, int w, int h, float scale) {
    s->inUse = true;
    s->tok = tok;
    s->serial = serial;
    s->w = w;
    s->h = h;
    s->scale = scale > 0 ? scale : 1.0f;
    {
        static bool s_dataLoaded = false;   /* cfg/历史进程级一份, 多窗共享 */
        if (!s_dataLoaded) {
            s_dataLoaded = true;
            CfgLoad();
            HistLoad();
            BuildInstructions();   /* CfgLoad 晚于 Init 的首次构建 — 存储里的
                                      自定义指令/样本条数措辞必须在此补进提示词 */
        }
    }
    AiToastEnsureIdentity();   /* 通知身份预建 (自有 AUMID + 开始菜单快捷方式; 幂等) —
                                  赶在首条后台通知之前注册, 横幅才弹 */
    SessLoadSkinOf(s);
    /* 新面板的网络态：有完整接口配置就是“就绪”，不要等第一次发送才从 0 改 1；
       0 在面板语义里是“未配置接口”，会让每扇新窗都误报未配置。 */
    s->netStatus = (!g_cfg.apiKey.empty() && !g_cfg.baseUrl.empty()) ? 1 : 0;
    QtPanelCreate(s);
}

void SessClose(AiSess* s) {
    AbortSend(s);
    SessSaveConv(s);   /* 未落库的当前对话保存 (关面板不丢) */
    s->inUse = false;
    if (s->job) { s_orphans.push_back(s->job); s->job = NULL; }   /* 流未完 → 孤儿 (泵清扫 join) */
    s->sending = false;   /* 作业已移交孤儿表, 会话不得停留发送态 — sending 唯一复位点在
                             泵的作业收尾分支, 而 jobless 会话被泵整段跳过, 漏复位 =
                             重开面板后停止钮指向空作业永远无效、输入也被 sending 闸封死 */
    s->msgs.clear();
    s->sampleSeen.clear();   /* 关闭 AI 助手 = 清空会话级样本去重缓存 (2026-09-27 用户口径) */
    s->ckpt.clear();         /* 检查点同款: 旧会话摘要不得灌进重开后的新对话 (new/load/delturn 已清, 唯独漏了关面板) */
    s->ckptCovered = 0;
    s->curId = 0;
    QtPanelDestroy(s);
}

/* 会话级样本去重缓存 ← 聊天记录重建 (2026-09-27 用户口径"打开会话要重新从聊天记录中恢复"):
 * 扫 role==2 步骤的 res8 (「结果」载荷), files 数组首槽 = 引擎 FileId (run_search 与
 * get_window_selection 同形态) — 模型见过的条目重新进缓存。msgs 空 = 清空 (新会话/删除)。
 * 仅 UI 线程 (load/new/del/delturn 等命令路径)。 */
void SessRebuildSampleSeen(AiSess* s) {
    s->sampleSeen.clear();
    for (const AiMsg& m : s->msgs) {
        if (m.role != 2) continue;
        for (const AiToolStep& st : m.steps) {
            if (st.res8.empty()) continue;
            Jv v = JsonParseW(W8(st.res8.c_str()));
            if (v.t != 5) continue;
            const Jv* fl = v.Get(L"files");
            if (!fl || fl->t != 4) continue;
            for (const Jv& e : fl->arr)
                if (e.t == 4 && !e.arr.empty() && e.arr[0].t == 2)
                    s->sampleSeen.insert((int)e.arr[0].num);
        }
    }
}

void SendCurrent(AiSess* s, const std::wstring& textIn, const std::vector<AiAttach>* attsIn) {
    if (s->sending || !g_host) return;
    std::wstring text = TrimW(textIn);
    /* 附件闸门 (前端已挡一轮, 这里兜底): 能力勾选/类型/大小/数量 — 越闸项剔除并逐项提示 */
    std::vector<AiAttach> atts;
    if (attsIn) {
        for (const AiAttach& a : *attsIn) {
            if (atts.size() >= AI_ATT_MAX) {
                WebToast(s, "每条消息最多 4 个附件, 多余的已忽略", XJS_PLUGIN_TOAST_WARN);
                break;
            }
            static const wchar_t* const MIME[3] = { L"data:image/", L"data:video/", L"data:audio/" };
            static const wchar_t* const KIND[3] = { L"图片", L"视频", L"音频" };
            static const size_t CAP[3] = { AI_ATT_IMG_MAX, AI_ATT_VIDEO_MAX, AI_ATT_AUDIO_MAX };
            if (a.kind < 0 || a.kind > 2 || a.dataUrl.rfind(MIME[a.kind], 0) != 0) continue;   /* 坏条目静默丢 */
            bool capOn = a.kind == 0 ? g_cfg.img : a.kind == 1 ? g_cfg.video : g_cfg.audio;   /* 活动档案镜像 */
            if (!capOn) {
                WebToast(s, U8(std::wstring(L"当前模型未开启") + KIND[a.kind]
                               + L"输入 (接口设置中勾选), 该附件已忽略").c_str(), XJS_PLUGIN_TOAST_WARN);
                continue;
            }
            if (a.dataUrl.size() > CAP[a.kind]) {
                WebToast(s, U8(std::wstring(KIND[a.kind]) + L"过大 (超上限), 该附件已忽略").c_str(),
                         XJS_PLUGIN_TOAST_WARN);
                continue;
            }
            atts.push_back(a);
        }
    }
    if (text.empty() && atts.empty()) return;
    if (g_cfg.apiKey.empty()) {
        WebToast(s, "尚未配置接口密钥 — 请点右上角 接口设置 填写", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    const std::string url8 = AiBuildResponsesUrl(g_cfg.baseUrl);
    if (url8.empty()) {
        WebToast(s, "接口地址未配置或格式无效 — 请点右上角 接口设置 填写", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    AiMsg um;
    um.role = 0;
    um.text = text;
    um.atts = std::move(atts);
    s->msgs.push_back(um);
    SessTrimMsgs(s->msgs);
    WebTouch(s);
    /* 请求要素快照 (线程只读这些; 请求体每轮在 worker 构建 — input 随工具往返增长) */
    AiJob* j = new AiJob();
    j->keyA = U8(g_cfg.apiKey);
    j->urlA = url8;
    j->tok = s->tok;   /* open_file 走宿主 OpenFile 的目标窗口 */
    InterlockedExchange(&j->policy, g_cfg.filePolicy);   /* 权限快照 (确认卡"允许"由 UI 更新) */
    InterlockedExchange(&j->execPolicy, g_cfg.execPolicy);
    InterlockedExchange(&j->syncRes, g_cfg.syncResults ? 1 : 0);   /* 结果同步勾选快照 */
    /* 同步目标窗结果对象 (UI 线程捕获; 完成事件回调用前自查 IsEffective) */
    j->syncWin = g_cfg.syncResults ? AgentWindowResultOf(s->tok) : NULL;
    /* 当前窗选中筛选分类 (UI 线程快照进作业; 环境快照向模型展示"用户此刻的查看口径",
     * worker 不碰窗口结果对象 — 窗口令牌本就只在 UI 线程解析)。
     * 引擎 JSON 多选口径 (2026-09-27): GetSelectedFilter 返回 ["图片","视频"] (全部=["全部"])
     * → 显示形 "图片、视频"; 非数组旧格式原样兜底。 */
    j->filterCur.clear();
    if (xjs_result* wr = AgentWindowResultOf(s->tok)) {
        const char* f = xjs_result_GetSelectedFilter(wr);
        if (f && *f) {
            Jv v = JsonParseW(W8(f));
            if (v.t == 4) {
                for (auto& e : v.arr)
                    if (e.t == 3 && !e.str.empty()) {
                        if (!j->filterCur.empty()) j->filterCur += L"、";
                        j->filterCur += e.str;
                    }
            }
            if (j->filterCur.empty()) j->filterCur = W8(f);
        }
    }
    InterlockedExchange(&j->execGrant, 0);   /* 新作业不带上一条消息的裁决标志 */
    InterlockedExchange(&j->execDeny, 0);
    /* Agent 行为/能力快照 (g_cfg 全库无锁, worker 严禁裸读 — 与 keyA/hostA/pathA 同口径;
     * 作业中改设置不影响在跑的作业) */
    j->cfgModel = g_cfg.model;
    j->cfgCtx = g_cfg.ctx;
    j->cfgMaxOut = g_cfg.maxOut;
    j->cfgImg = g_cfg.img;
    j->cfgVideo = g_cfg.video;
    j->cfgAudio = g_cfg.audio;
    j->cfgReasoning = g_cfg.reasoning;
    j->cfgWebSearch = g_cfg.webSearch;
    j->cfgNotifyDone = g_cfg.notifyDone;
    j->cfgSearchSample = g_cfg.searchSample;
    j->cfgMaxTurns = g_cfg.maxTurns;
    j->cfgCmdTimeoutSec = g_cfg.cmdTimeoutSec;
    j->cfgHttpTimeoutSec = g_cfg.httpTimeoutSec;
    j->cfgReadCapKB = g_cfg.readCapKB;
    /* 对话快照 (2026-09-27 用户口径"会话上下文不允许任何丢失"): role==2 工具卡片一并进
     * hist — AgentBuildBody 把步骤重建为 function_call/output 对跨轮完整重发, 模型始终
     * 记得此前做过什么、拿到过什么 (只发文字历史时模型对"第一轮搜了几次"全靠编造,
     * 会话-107 实锤); 当轮工具往返仍由 worker 在循环中累计。有附件的 role 0 即使无文字
     * 也要进上下文。 */
    for (auto& m : s->msgs)
        if (m.role == 2 ? !m.steps.empty() : (!m.text.empty() || !m.atts.empty())) j->hist.push_back(m);
    j->autoCompact = g_cfg.autoCompact;   /* 压缩开关发送时定格 */
    j->ckpt = s->ckpt;                    /* 检查点快照进作业 (worker 消费, 泵收尾抄回) */
    j->ckptCovered = s->ckptCovered;
    j->sampleSeenSess = s->sampleSeen;    /* 会话级样本去重缓存快照 (泵收尾抄回, ckpt 同款) */
    /* 记忆窗口: autoCompact 开 = 交给压缩按 token 管理 (不硬裁); 关 = maxCtxMsgs 条数硬裁
       (Agent 设置 4..200, 缺省 30 — 调大记得更早的问答, token 消耗也更大)。
       条数只数文字消息 (role 0/1, 与设置项口径一致); role==2 工具卡片随所属轮整体保留
       或整体裁掉 — 每条卡片的 call/output 对自包含, 从轮边界裁不会拆散配对 */
    if (!j->autoCompact) {
        size_t ctxN = g_cfg.maxCtxMsgs > 0 ? (size_t)g_cfg.maxCtxMsgs : 30;
        size_t seen = 0, start = j->hist.size();
        for (size_t i = j->hist.size(); i-- > 0; ) {
            if (j->hist[i].role == 2) continue;
            if (++seen > ctxN) {
                start = i + 1;   /* 该消息起整轮裁掉: 保留区从下一轮的提问 (role 0) 开始 */
                while (start < j->hist.size() && j->hist[start].role != 0) start++;
                break;
            }
        }
        if (start > 0 && start < j->hist.size())
            j->hist.erase(j->hist.begin(), j->hist.begin() + start);
    }
    while (!j->hist.empty() && j->hist.front().role != 0) j->hist.erase(j->hist.begin());
    s->job = j;
    s->sending = true;
    s->stepBase = (int)s->msgs.size();   /* 本作业工具卡片起点 (历史恢复的 role==2 卡片在其之前) */
    s->syncGen = -1;                     /* 世代对齐复位 (新作业 gen 从 0 起) */
    s->netStatus = g_cfg.apiKey.empty() ? 0 : s->netStatus;
    j->th = new std::thread([j]() { WorkerMain(j); });
    WebTouch(s);
    WebSyncSession(s);   /* msgs (新用户消息) + status (发送中) 即时跟手 */
}

static void PumpStreams() {
    bool histChanged = false;
    for (auto& s : g_sess) {
        AiJob* j = s.job;
        if (!s.inUse || !j) continue;
        std::wstring out, reason;
        int state = 0, phase = 0, stepsVer = 0;
        std::wstring err;
        bool truncated = false;
        int gen = 0;
        std::vector<AiToolStep> steps;
        EnterCriticalSection(&j->cs);
        out = j->out;
        reason = j->reason;
        state = j->state;
        phase = j->phase;
        err = j->err;
        truncated = j->truncated;
        gen = j->gen;
        stepsVer = j->stepsVersion;
        if (stepsVer != s.lastStepsVer) steps = j->steps;   /* 有变化才拷 (少一次全量复制) */
        LeaveCriticalSection(&j->cs);
        /* 工具卡片同步: steps 镜像 → 本作业 (stepBase 起) 的 role==2 消息 (追加只增;
         * 内容按版本对齐; 用户已点过确认卡的 (state 4→3) 不回写 — UI 裁决优先)。
         * 历史恢复的 role==2 卡片在 stepBase 之前, 不得被新作业的步骤误配覆盖。
         * 恒在 state 分支之前执行 (2026-09-29 修复): worker 侧"最终步骤完成发布"与"state 置位"
         * 是两个临界区先后发 — 泵若先见到收尾态, 收尾分支曾只清扫不镜像, 最后一张工具卡被
         * 翻成"已中止"、res8 永不落库 (重开回放缺 function_call/output 对)。 */
        if (!steps.empty()) {
            int have = 0;
            for (int i = s.stepBase; i < (int)s.msgs.size(); i++)
                if (s.msgs[i].role == 2) have++;
            /* 挂新卡片前摘掉尾部空文本气泡 (模型无文字直出工具的轮次留下的占位泡) */
            if (!s.msgs.empty() && s.msgs.back().role == 1 &&
                s.msgs.back().text.empty() && s.msgs.back().reason.empty()) {
                s.msgs.pop_back();
                WebTouch(&s);
            }
            while (have < (int)steps.size()) {
                AiMsg cm;
                cm.role = 2;
                s.msgs.push_back(cm);
                have++;
                WebTouch(&s);
            }
            int seen = 0;
            for (int i = s.stepBase; i < (int)s.msgs.size(); i++) {
                AiMsg& m = s.msgs[i];
                if (m.role != 2 || seen >= (int)steps.size()) continue;
                bool uiResolved = (m.steps.size() == 1 && m.steps[0].state == 3 &&
                                   steps[seen].state == 4);   /* 确认卡已允许/拒绝: 保持 UI 态 */
                bool changed = (int)m.steps.size() != 1 ||
                               !(steps[seen] == m.steps[0]);   /* operator== (排除 open/adj) —
                               字段清单唯一事实源在 ai_assistant.h; 曾是 14 字段手抄清单,
                               与 dst 拷贝清单漂移 (adj 靠"必伴随询问态"隐式约定兜底) */
                if (changed && !uiResolved) {
                    m.steps.assign(1, steps[seen]);
                    WebTouch(&s);
                }
                seen++;
            }
            s.lastStepsVer = stepsVer;
        }
        /* 用量累计: 每轮 response.completed 的 usage 取一次 (对齐参考实现:
           累计=计费量; 上下文占用/速度只认最近一轮)。
           恒在 state 分支之外取 (2026-09-29 修复): state==0 门内取 = 末轮 usage 在
           "worker 置收尾态先于本拍泵"时整段漏计 */
        bool takeUsage = false;
        AiJob::TurnUsage tu;
        ULONGLONG outMs = 0;
        EnterCriticalSection(&j->cs);
        if (j->turnUsage.has && !j->turnUsageTaken) {
            j->turnUsageTaken = true;
            tu = j->turnUsage;
            outMs = j->turnOutMs;
            takeUsage = true;
        }
        LeaveCriticalSection(&j->cs);
        if (takeUsage) {
            s.uPrompt += tu.prompt;
            s.uCompletion += tu.completion;
            s.uTotal += tu.total ? tu.total : (tu.prompt + tu.completion);
            s.uCacheHit += tu.cacheHit;
            s.uLastPrompt = tu.prompt;
            s.uLastCompletion = tu.completion;
            s.uLastCacheHit = tu.cacheHit;
            s.uTokPerSec = (outMs > 200 && tu.completion > 0)
                ? (double)tu.completion / ((double)outMs / 1000.0) : 0.0;
            s.usageHas = s.usageHas || tu.prompt > 0 || tu.completion > 0;
        }
        if (state == 0) {
            if (gen != s.syncGen) {
                /* 世代变化 = worker 丢弃半截流重新生成 (传输中断/空响应重试/超限自愈):
                 * 尾部文本气泡重置为当前 out (通常已清空) — 泵只在文本变化时覆写尾部气泡,
                 * 不重置的话重生成的流会叠加在上一轮残文后面 */
                s.syncGen = gen;
                if (!s.msgs.empty() && s.msgs.back().role == 1) {
                    AiMsg& back = s.msgs.back();
                    if (back.text != out || back.reason != reason) {
                        back.text = out;
                        back.reason = reason;
                        WebTouch(&s);
                    }
                }
            }
            /* 工具执行期: 冻结文本气泡; 若尾部挂着空文本气泡 (本轮无文字输出) 摘掉 */
            if (phase == 1) {
                if (!s.msgs.empty() && s.msgs.back().role == 1 &&
                    s.msgs.back().text.empty() && s.msgs.back().reason.empty()) {
                    s.msgs.pop_back();
                    WebTouch(&s);
                }
            } else if (!out.empty() || !reason.empty() || s.msgs.empty() || s.msgs.back().role != 1) {
                if (s.msgs.empty() || s.msgs.back().role != 1) {
                    AiMsg am;
                    am.role = 1;
                    s.msgs.push_back(am);
                    WebTouch(&s);
                }
                AiMsg& back = s.msgs.back();
                if (back.text != out || back.reason != reason) {
                    back.text = out;
                    back.reason = reason;
                    /* 不 WebTouch: 末条流式增长走 WebSyncSession 的 last 增量径 */
                }
            }
        } else {
            /* 收尾: 状态落消息 + 中止的执行中/询问中卡片落败 (state 4 = 挂起等裁决的
               run_command 卡, 作业没了就再无人裁决) + 落库 + join + 清作业 */
            /* 压缩检查点 / 会话级样本去重缓存收尾抄回 — 曾嵌在上面的 state==0 分支内而
               条件写 state!=0, 恒假为死代码 (2026-09-28 修复): 检查点抄回会话份供下一次
               发送复用 (不重摘); 会话级样本去重回答完成不清空 (会话关闭/切换才清,
               2026-09-27 用户口径); worker 收尾后不再改, 各抄一次 */
            if (!j->ckptTaken) {
                EnterCriticalSection(&j->cs);
                s.ckpt = j->ckpt;
                s.ckptCovered = j->ckptCovered;
                j->ckptTaken = true;
                LeaveCriticalSection(&j->cs);
            }
            EnterCriticalSection(&j->cs);
            s.sampleSeen = std::move(j->sampleSeenSess);
            LeaveCriticalSection(&j->cs);
            for (auto& m : s.msgs)
                for (auto& st : m.steps)
                    if (st.state == 0 || st.state == 1 || st.state == 4) { st.state = 3; st.err = L"已中止"; }
            if (s.msgs.empty() || s.msgs.back().role != 1) {
                AiMsg am;
                am.role = 1;
                s.msgs.push_back(am);
            }
            AiMsg& back = s.msgs.back();
            back.text = out;
            back.reason = reason;
            if (state == 3) {
                if (back.text.empty()) back.text = L"已停止生成";
                else back.text += L"\n\n*(已停止生成)*";
                if (!err.empty()) s.netStatus = 2;
            } else if (state == 2) {
                s.netStatus = 2;
                back.err = true;
                std::wstring et = err;
                back.text = back.text.empty() ? (L"请求失败: " + et) : (back.text + L"\n\n请求失败: " + et);
            } else {
                s.netStatus = 1;
                if (truncated) back.text += L"\n\n*(回答已截断)*";
            }
            s.sending = false;
            WebTouch(&s);
            SessTrimMsgs(s.msgs);
            s.curId = HistUpsert(s.curId, s.msgs);
            histChanged = true;
            s.job = NULL;
            s.lastStepsVer = -1;
            if (j->th) {
                j->th->join();   /* state 已置 = 线程将尽, join 只等收尾微秒 */
                delete j->th;
                j->th = NULL;
            }
            delete j;
        }
        WebSyncSession(&s);
    }
    if (histChanged) WebSyncHist();
    /* 孤儿清扫 (会话已关而流未完) */
    for (size_t i = 0; i < s_orphans.size();) {
        AiJob* j = s_orphans[i];
        bool done = false;
        EnterCriticalSection(&j->cs);
        done = j->state != 0;
        LeaveCriticalSection(&j->cs);
        if (done) {
            if (j->th) { j->th->join(); delete j->th; }
            delete j;
            s_orphans.erase(s_orphans.begin() + i);
        } else {
            i++;
        }
    }
}

/* ==================== 消息窗口 / UI 投递 (流式泵) ==================== */

static void AiUiMessageDispatch(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case XJS_AI_STREAM:
            PumpStreams();
            break;
        case XJS_AI_UIJOB:
            AgentUiDispatch((AiUiJob*)lParam);   /* 工具编组: agent 工作线程投递的宿主扩展 API 调用 */
            break;
        case XJS_AI_MANUALWRITE:
            AgentManualWriteDrain((long long)(intptr_t)lParam, (long)wParam);
            break;   /* 手动重放 lua_exec 的写盘收口 (完成事件回调转投; UI 线程执行确认框/Toast) */
        case XJS_AI_TESTDONE:
            WebConnTestDone((void*)lParam);
            break;   /* 接口测试完成: UI 线程推 testResult (所有权随消息移交, 内部 delete) */
        case XJS_AI_RENAMEDONE:
            RenameDoneDrain((void*)lParam);
            break;   /* 一句话解析完成: UI 线程反向 msg.send 回 batch-rename */
        default:
            break;
    }
}

#ifdef _WIN32
static LRESULT CALLBACK AiMsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case XJS_AI_STREAM:
        case XJS_AI_UIJOB:
        case XJS_AI_MANUALWRITE:
        case XJS_AI_TESTDONE:
        case XJS_AI_RENAMEDONE:
            AiUiMessageDispatch(msg, wParam, lParam);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

bool AiMsgWndCreate() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = AiMsgWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"XjsAiAssistantMsg";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_msgwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"XjsAiAssistantMsg", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                               wc.hInstance, NULL);
    return g_msgwnd != NULL;
}

void AiMsgWndDestroy() {
    if (g_msgwnd) { DestroyWindow(g_msgwnd); g_msgwnd = NULL; }
    UnregisterClassW(L"XjsAiAssistantMsg", GetModuleHandleW(NULL));
}
#else
/* 非 Windows：用 QObject 上下文 + queued invoke 把工作线程投递到 UI 线程事件循环，
 * 不再依赖 Win32 消息窗口；对象销毁时 Qt 自动丢弃尚未执行的投递。 */
static QObject* s_uiDispatcher = nullptr;

BOOL AiUiPostMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!s_uiDispatcher) return FALSE;
    QMetaObject::invokeMethod(s_uiDispatcher, [msg, wParam, lParam]() {
        AiUiMessageDispatch(msg, wParam, lParam);
    }, Qt::QueuedConnection);
    return TRUE;
}

bool AiMsgWndCreate() {
    if (!QCoreApplication::instance()) return false;
    if (!s_uiDispatcher) s_uiDispatcher = new QObject();
    g_msgwnd = (HWND)s_uiDispatcher;
    return g_msgwnd != NULL;
}

void AiMsgWndDestroy() {
    delete s_uiDispatcher;
    s_uiDispatcher = nullptr;
    g_msgwnd = NULL;
}
#endif
