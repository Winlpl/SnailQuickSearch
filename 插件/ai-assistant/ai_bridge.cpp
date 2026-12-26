/*
 * ai_bridge.cpp — AI 助手 Qt 面板的宿主桥 (Qt 版精简实现)
 *
 * Qt 面板（ai_panel_qt.cpp）直接绘制控件树，没有 WebView2 子窗口 / mermaid.min.js /
 * katex / WebMessage 推送协议。这里只保留面板仍依赖的公共逻辑：
 *   - WebCommand    面板按钮/配置页发来的 JSON 命令分发（发送/停止/历史/权限/设置等）
 *   - 路径解析梯子   ClickablePath / 图标缓存（回答里的路径链接点击与右键补齐）
 *   - 接口测试线程   设置页「测试」钮的异步连接测试 + 收尾 join
 *   - 系统通知闸     AiPanelHostForeground（前台不弹 Win10 完成提醒）
 *   - 面板同步薄包装 WebToast / WebSyncSession / WebPushSkin / WebTouch
 * 线程: 全部仅 UI 线程（接口测试工作线程除外，结果经 XJS_AI_TESTDONE 回投）。
 */
#include "ai_assistant.h"
#include "ai_panel_qt.h"
#include <shellapi.h>
#include <map>
#include <thread>
#include <vector>

/* ---- 接口测试线程收编: 登记进 s_connTracks，Shutdown (g_msgwnd 销毁前) 宽限 join。
 * done 旗标补 std::thread 没有定时 join 的缺口；宽限到点 detach = 不挡退出。 */
struct ConnTestJob {
    AiSess* s;
    std::wstring url, key, model;
};
struct ConnTestResult {
    AiSess* s;
    bool ok;
    std::wstring msg;
};
struct ConnTestTrack {
    std::thread th;
    volatile LONG done = 0;   /* 线程出口置 1 (PostMessage 之后) */
};
static SRWLOCK s_connLock = SRWLOCK_INIT;
static std::vector<ConnTestTrack*> s_connTracks;

/* 在途接口测试线程收尾 (XjsPlugin_Shutdown 在 DestroyWindow(g_msgwnd) 之前调用)：
   宽限 2s 与 AbortAndJoinAll 同口径；网络超时上限 ~30s，常态 1-2s 内已完。 */
void AiBridgeShutdown() {
    ULONGLONG deadline = GetTickCount64() + 2000;
    AcquireSRWLockExclusive(&s_connLock);
    std::vector<ConnTestTrack*> tracks;
    tracks.swap(s_connTracks);
    ReleaseSRWLockExclusive(&s_connLock);
    for (ConnTestTrack* tk : tracks) {
        while (!InterlockedCompareExchange(&tk->done, 0, 0) && GetTickCount64() <= deadline)
            Sleep(30);
        if (!tk->th.joinable()) { delete tk; continue; }
        if (InterlockedCompareExchange(&tk->done, 0, 0)) {
            tk->th.join();
            delete tk;
        } else {
            /* 宽限到点放行：线程出口还要写 tk->done，track 留活不删 */
            tk->th.detach();
        }
    }
}

/* 面板宿主前台判定（系统通知闸）：本进程任意窗口在前台即视为「人在场」，
   不弹完成/失败通知；旧 WebView2 版只认 s_panelHosts（Qt 面板不登记 → 恒 false）。 */
bool AiPanelHostForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == GetCurrentProcessId()) return true;
    return false;
}

/* ---- Qt 面板同步薄包装 ---- */
void WebToast(AiSess* s, const char* utf8, int kind) { QtPanelToast(s, utf8, kind); }
void WebSyncSession(AiSess* s) { QtPanelSync(s); }
void WebPushSkin(AiSess* s) { QtPanelApplySkin(s); }
void WebSyncHist() {}
void WebTouch(AiSess* s) { if (s) s->pushStamp++; }

static void CfgBroadcast() {
    for (auto& ss : g_sess) {
        if (!ss.inUse) continue;
        WebSyncSession(&ss);
    }
}

/* ---- 点击链接的路径解析 (前端 linkifyPaths 的兜底, 2026-09-25) ---- */

/* 名字归一化 (模糊比对用): 全角 ASCII 区折叠半角、去空白、小写 —
 * 模型照抄的路径常见全半角/空格漂移 ("决战! 碧游村" vs 真名 "决战！碧游村") */
static std::wstring NormFoldName(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c >= 0xFF01 && c <= 0xFF5E) c = (wchar_t)(c - 0xFEE0);
        if (c == L' ' || c == 0x3000 || c == 0x00A0 || c == L'\t') continue;
        out += (wchar_t)towlower(c);
    }
    return out;
}

/* 最长公共子序列长度 (名字都是短串, 全量 DP) — 字符级抄写错 ("折磨"写成"折腾"、
 * "粗暴"写成"祖暴") 折叠不掉, 只有相似度能救 */
static int LcsLen(const std::wstring& a, const std::wstring& b) {
    size_t W = b.size() + 1;
    std::vector<int> dp((a.size() + 1) * W, 0);
    for (size_t i = 1; i <= a.size(); i++)
        for (size_t j = 1; j <= b.size(); j++)
            dp[i * W + j] = (a[i - 1] == b[j - 1])
                ? dp[(i - 1) * W + (j - 1)] + 1
                : (dp[(i - 1) * W + j] >= dp[i * W + (j - 1)] ? dp[(i - 1) * W + j] : dp[i * W + (j - 1)]);
    return (int)dp[a.size() * W + b.size()];
}

/* 名字模糊校正 (解析梯子的一级): 父目录真实存在时枚举磁盘子项, 按归一化+LCS 相似度
 * (≥72%) 找最接近的真名 — 命中即取磁盘权威拼写, 显示与点击随之校正; 全不中 = false。
 * 缩写过的名字 (模型用 ... 省略中间) 与真名长度差太远, 相似度不够, 天然落不进来 (保持纯文本)。 */
static bool FuzzyChildResolve(const std::wstring& cand, std::wstring* out) {
    size_t pos = cand.find_last_of(L'\\');
    if (pos == std::wstring::npos || pos == 0 || pos + 1 >= cand.size()) return false;
    std::wstring parent = cand.substr(0, pos);
    if (parent.size() == 2 && parent[1] == L':') parent += L"\\";
    DWORD a = GetFileAttributesW(parent.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
    std::wstring want = NormFoldName(cand.substr(pos + 1));
    if (want.size() < 3 || want.size() > 256) return false;   /* 超长候选跳过模糊校正层:
        LCS 是 O(名长×want长) 全量 DP 且在本函数逐子项调用 — 粘连进来的超长 token 会把
        UI 线程卡在枚举×DP 上 (候选来自模型输出, 长度不可信); 存在性梯子照常兜底 */
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((parent + (parent.back() == L'\\' ? L"*" : L"\\*")).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::wstring best;
    int bestScore = 0;
    size_t bestDiff = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring have = NormFoldName(fd.cFileName);
        if (have.empty()) continue;
        int score = 0;
        if (have == want) {
            score = 100;
        } else {
            size_t m = have.size() > want.size() ? have.size() : want.size();
            int l = LcsLen(have, want);
            if (l * 100 >= (int)(m * 72)) score = l * 100 / (int)m;   /* 相似度门槛 */
        }
        size_t diff = have.size() > want.size() ? have.size() - want.size() : want.size() - have.size();
        if (score > bestScore || (score > 0 && score == bestScore && diff < bestDiff)) {
            bestScore = score;
            best = fd.cFileName;
            bestDiff = diff;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (bestScore <= 0) return false;
    *out = parent + (parent.back() == L'\\' ? L"" : L"\\") + best;
    return true;
}

/* ---- 存在性梯子本体 ----
 * 前端把路径后的词贪婪并进链接 (空格粘连)、句尾闭合标点剥出链接外, 链接串因此可能比
 * 真路径长或短一截。每层依次试: 原样 → 补一个被剥的闭合标点 → 剥尾部普通标点 →
 * (层内末位) 名字模糊校正; 层序 = more 词向后并 → 整串 → 按空格从尾部逐段回退。
 * 存在性以文件系统为准, 命中后能进索引 (GetFileIdByPath) 就给 fid 走宿主 OpenFile。
 * 返回 ≥0 = 索引 FileId; -1 = 文件系统存在但不在索引 (outPath=可用路径); -2 = 全不中。 */
static int ResolveClickablePath(xjs_engine* eng, const std::wstring& raw,
                                const std::wstring& more, std::wstring* outPath)
{
    static const wchar_t* const closers[] = {
        L")", L"）", L"]", L"】", L"」", L"』", L"》", L"'", L"\"", L"!", L"。"
    };
    auto hit = [&](const std::wstring& p, int* fid)->bool {
        bool drive = p.size() >= 4 && p[1] == L':';           /* "C:\a" 起 */
        bool unc   = p.size() >= 5 && p[0] == L'\\' && p[1] == L'\\';
        if (!drive && !unc) return false;                     /* 拒绝 "C:" 一类退化候选 */
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
        *fid = -1;
        if (eng) {
            int f = xjs_db_GetFileIdByPath(eng, U8(p).c_str());
            if (f >= 0) *fid = f;
        }
        *outPath = p;                                         /* 命中即落账可用路径 */
        return true;
    };
    auto trailPunct = [](wchar_t ch)->bool {
        return ch == L'.' || ch == L',' || ch == L';' || ch == L':' || ch == L'!' || ch == L'?' ||
               ch == L'\'' || ch == L'"' || ch == 0x2026 /* … */ ||
               ch == L'，' || ch == L'。' || ch == L'；' || ch == L'！' || ch == L'？';
    };
    /* 正文截断变体: 第一个"全角标点/句读后紧跟汉字或另一全角标点"处切 —
     * 前端已不再猜名字边界, 候选常把路径后的正文 ("F:\a\b，然后查看") 整段吞进来,
     * 这里作为存在性检验的变体还原 (名字里真含全角标点的由全量候选先命中, 轮不到它) */
    auto proseCut = [](const std::wstring& s)->std::wstring {
        auto isCm = [](wchar_t c) {
            return (c >= 0x3000 && c <= 0x303F) || (c >= 0xFF01 && c <= 0xFF5E) || (c >= 0x2010 && c <= 0x2027);
        };
        auto isCjk = [](wchar_t c) {
            return (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF);
        };
        for (size_t i = 0; i + 1 < s.size(); i++)
            if (isCm(s[i]) && (isCjk(s[i + 1]) || isCm(s[i + 1])))
                return s.substr(0, i);
        return s;
    };
    /* 失衡闭合标点剥除变体 (正文括号包住了路径: "(见 F:\a\b) 其余" 的 ")") —
     * 平衡的名字后缀 ("美人鱼 (2016)") 不动; 逐个剥并重数配平 */
    auto stripUnbalanced = [](const std::wstring& s)->std::wstring {
        const wchar_t* cl = L")）]}】」』》〉";
        const wchar_t* op = L"(（[{【「『《〈";
        std::wstring out = s;
        for (;;) {
            if (out.empty()) break;
            const wchar_t* cp = wcschr(cl, out.back());
            if (!cp) break;
            wchar_t c = out.back(), o = op[cp - cl];
            long no = 0, nc = 0;
            for (wchar_t ch : out) { if (ch == o) no++; else if (ch == c) nc++; }
            if (nc > no) out.pop_back(); else break;
        }
        return out;
    };
    auto tryOne = [&](const std::wstring& p)->int {           /* ≥0=fid -1=fs存在 -2=不中 */
        std::wstring vars[3];                                 /* 全量优先 (名字里的全角标点靠它命中) */
        int nv = 0;
        vars[nv++] = p;
        {
            std::wstring pc = proseCut(p);
            if (pc.size() < p.size() && pc.size() >= 4) vars[nv++] = pc;
            std::wstring ub = stripUnbalanced(p);
            if (ub.size() < p.size() && ub != pc) vars[nv++] = ub;
        }
        for (int vi = 0; vi < nv; vi++) {
            int f = -999;
            if (hit(vars[vi], &f)) return f;
            for (const wchar_t* cl : closers)
                if (hit(vars[vi] + cl, &f)) return f;
        }
        std::wstring p0 = p;   /* 尾部普通标点剥除变体 (空格断词把 "F:\a\b," 连逗号吞进链接的余量) */
        while (!p0.empty() && trailPunct(p0.back())) p0.pop_back();
        if (!p0.empty() && p0 != p) {
            int f = -999;
            if (hit(p0, &f)) return f;
            for (const wchar_t* cl : closers)
                if (hit(p0 + cl, &f)) return f;
        }
        return -2;
    };
    /* more 词 (≤4, 空白分隔; more 由前端截自链接后紧随的原文, ≤100 字符) */
    std::wstring words[4];
    int nw = 0;
    for (size_t s = 0; s < more.size() && nw < 4; ) {
        while (s < more.size() && iswspace(more[s])) s++;
        size_t e = s;
        while (e < more.size() && !iswspace(more[e])) e++;
        if (e > s) words[nw++] = more.substr(s, e - s);
        s = e;
    }
    int f;
    int fuzzyLeft = 2;   /* 模糊校正限额/路径 (父目录枚举有成本; 前两层已覆盖 抄写错+粘连 两种漂移) */
    auto tryLayer = [&](const std::wstring& p)->int {
        f = tryOne(p);
        if (f != -2) return f;
        if (fuzzyLeft > 0) {
            fuzzyLeft--;
            std::wstring real;
            if (FuzzyChildResolve(p, &real)) {
                f = tryOne(real);   /* 真名再过一遍 hit() (落账 fid/可用路径) */
                if (f != -2) return f;
            }
        }
        return -2;
    };
    std::wstring ext = raw;                                   /* ① 向后继续解析 (最长优先) */
    for (int k = 0; k < nw; k++) {
        ext += L" ";
        ext += words[k];
        f = tryOne(ext);
        if (f != -2) return f;
    }
    f = tryLayer(raw);                                        /* ② 整串 (+名字模糊校正) */
    if (f != -2) return f;
    std::wstring cur = raw;                                   /* ③ 向前回退 (去尾词, 每层 +模糊校正) */
    for (;;) {
        size_t sp = cur.find_last_of(L' ');
        if (sp == std::wstring::npos) break;
        std::wstring head = cur.substr(0, sp);
        while (!head.empty() && (head.back() == L' ' || head.back() == L'\t')) head.pop_back();
        if (head.empty()) break;
        cur = head;
        f = tryLayer(cur);
        if (f != -2) return f;
    }
    return -2;
}

/* ---- 引擎图标 → data URL (PNG, 引擎 GetFileIco 同步模式) ----
 * 缓存键: 目录 "<dir>" / 无扩展名 "<noext>" / 小写扩展名 — 这三类图标本就全局一致 (所有 .txt
 * 同一个记事本图标), 扩展名键命中率高且不随会话膨胀; 但 exe/lnk/msi 等**图标随文件本身**
 * (每个 exe 一个样), 必须按完整路径缓存 — 曾一律用扩展名键, 第一个被提取的 exe 污染全部
 * exe 链接 (网易云显示酷狗图标, 2026-09-28 实锤)。超 256 项整表清, 校验是周期性的自动重建;
 * 新提取按批限额 (fresh 计数) — UI 线程一次解几十个图标会卡帧; agent 占用 g_agentCs 时
 * AgentFetchFileIco 返回 NULL 即跳过, 下一轮校验再试。 */
static std::map<std::wstring, std::wstring> g_icoCache;
static SRWLOCK g_icoCs = SRWLOCK_INIT;
static bool IcoDataUrlOf(int fid, const std::wstring& path, int* fresh, std::wstring* out) {
    if (fid < 0 || path.size() < 3) return false;
    bool isDir = false;
    DWORD a = GetFileAttributesW(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) isDir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring key = isDir ? L"<dir>" : L"<noext>";
    if (!isDir) {
        size_t dot = path.find_last_of(L'.');
        size_t seg = path.find_last_of(L'\\');
        if (dot != std::wstring::npos && (seg == std::wstring::npos || dot > seg + 1)) {
            std::wstring e = path.substr(dot + 1);
            if (e.size() <= 8) {
                for (auto& c : e) c = (wchar_t)towlower(c);
                static const wchar_t* kPerFileIco[] = {
                    L"exe", L"lnk", L"msi", L"com", L"scr", L"url", L"ico", L"cur" };
                bool perFile = false;
                for (const wchar_t* x : kPerFileIco) if (e == x) { perFile = true; break; }
                if (perFile) {
                    key = L"p:";
                    for (wchar_t c : path) key += (wchar_t)towlower(c);
                } else {
                    key = e;
                }
            } else {
                /* >8 字符的扩展名不做扩展名键: 与真无扩展名文件共享 <noext> 槽 = 图标
                 * 交叉污染 (同 "第一个 exe 污染全部 exe" 坑的入口), 退回随文件路径键 */
                key = L"p:";
                for (wchar_t c : path) key += (wchar_t)towlower(c);
            }
        }
    }
    {
        AcquireSRWLockShared(&g_icoCs);
        auto it = g_icoCache.find(key);
        if (it != g_icoCache.end()) { *out = it->second; ReleaseSRWLockShared(&g_icoCs); return true; }
        ReleaseSRWLockShared(&g_icoCs);
    }
    if (*fresh <= 0) return false;
    int len = 0;
    const void* png = AgentFetchFileIco(fid, &len);
    if (!png || len <= 0) return false;
    static const wchar_t* b64 = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring url = L"data:image/png;base64,";
    url.reserve((size_t)len * 4 / 3 + 32);
    const unsigned char* p = (const unsigned char*)png;
    for (int i = 0; i < len; i += 3) {
        unsigned b0 = p[i], b1 = i + 1 < len ? p[i + 1] : 0, b2 = i + 2 < len ? p[i + 2] : 0;
        url += b64[b0 >> 2];
        url += b64[((b0 & 3) << 4) | (b1 >> 4)];
        url += i + 1 < len ? b64[((b1 & 15) << 2) | (b2 >> 6)] : L'=';
        url += i + 2 < len ? b64[b2 & 63] : L'=';
    }
    {
        AcquireSRWLockExclusive(&g_icoCs);
        if (g_icoCache.size() > 256) g_icoCache.clear();
        g_icoCache[key] = url;
        ReleaseSRWLockExclusive(&g_icoCs);
    }
    *fresh -= 1;
    *out = url;
    return true;
}

/* ==================== 面板命令分发 (Qt 面板 → 插件逻辑) ==================== */

void WebCommand(AiSess* s, const Jv& msg) {
    std::wstring c = msg.S(L"c");
    if (!s->bootDone) return;   /* ready 之前的命令一律忽略 */
    if (c == L"send") {
        /* atts = 多模态附件 (k=kind, u=data URL, n=文件名); 越闸项 SendCurrent 里剔除并提示 */
        std::vector<AiAttach> atts;
        const Jv* av = msg.Get(L"atts");
        if (av && av->t == 4) {
            for (const Jv& e : av->arr) {
                if (e.t != 5) continue;
                AiAttach a;
                const Jv* k = e.Get(L"k");
                a.kind = (k && k->t == 2) ? (int)k->num : 0;
                a.dataUrl = e.S(L"u");
                a.name = e.S(L"n");
                if (a.dataUrl.empty()) continue;
                atts.push_back(std::move(a));
            }
        }
        SendCurrent(s, msg.S(L"text"), &atts);
        return;
    }
    if (c == L"stop") {
        if (!s->job && s->sending) {   /* 兜底自愈: 挂着发送态却没有作业 (任何路径漏复位)
                                           时, 停止钮至少能把会话放回空闲 — 该钮永不失效 */
            s->sending = false;
            WebSyncSession(s);
            return;
        }
        AbortSend(s);
        return;
    }
    if (c == L"close") {
        if (HOST_PANEL_OK && g_host) g_host->PanelClose(g_ctx, s->tok);
        return;
    }
    if (c == L"profSave") {
        /* 保存表单到活动档案 (一条都没有时 = 建第一条再用)。
         * 密钥留空 = 保留已存密钥 — 前端永不持有明文 (面板密钥框恒空),
         * 若照"表单为权威"处理, 切到别的档案随手一存就会把密钥抹掉。 */
        AiProfile* p = CfgActive();
        if (!p) {
            AiProfile np;
            np.id = CfgGenProfileId();
            g_cfg.profiles.push_back(std::move(np));
            p = CfgActive();
            if (!p) return;
        }
        const Jv* v;
        if ((v = msg.Get(L"name")) != NULL && v->t == 3) p->name = TrimW(v->str);
        if ((v = msg.Get(L"url")) != NULL && v->t == 3) p->baseUrl = TrimW(v->str);
        if ((v = msg.Get(L"model")) != NULL && v->t == 3) p->model = TrimW(v->str);
        if ((v = msg.Get(L"key")) != NULL && v->t == 3 && !TrimW(v->str).empty()) p->apiKey = TrimW(v->str);
        if ((v = msg.Get(L"ctx")) != NULL && v->t == 2) p->ctx = CfgClampTok(v->num);
        if ((v = msg.Get(L"max")) != NULL && v->t == 2) p->maxOut = CfgClampTok(v->num);
        if ((v = msg.Get(L"reasoning")) != NULL && v->t == 1) g_cfg.reasoning = v->b;
        if ((v = msg.Get(L"img")) != NULL && v->t == 1) p->img = v->b;
        if ((v = msg.Get(L"video")) != NULL && v->t == 1) p->video = v->b;
        if ((v = msg.Get(L"audio")) != NULL && v->t == 1) p->audio = v->b;
        CfgApplyActive();
        CfgSave();
        CfgBroadcast();
        return;
    }
    if (c == L"profNew") {   /* 新建 / 复制档案并切过去 (新建的目的就是要用它) */
        if ((int)g_cfg.profiles.size() >= AiProfileMax) {
            WebToast(s, "最多只能保存 50 个模型", XJS_PLUGIN_TOAST_WARN);
            return;
        }
        AiProfile np;
        np.id = CfgGenProfileId();
        const Jv* d = msg.Get(L"dup");
        if (d && d->t == 1 && d->b) {   /* 复制: 密钥不出宿主, 在 C++ 侧随档案一起搬 */
            const AiProfile* src = CfgActive();
            if (src) {
                np.name = CfgDisplayName(src) + L" 副本";
                np.baseUrl = src->baseUrl;
                np.apiKey = src->apiKey;
                np.model = src->model;
                np.ctx = src->ctx;
                np.maxOut = src->maxOut;
                np.img = src->img;
                np.video = src->video;
                np.audio = src->audio;
            }
        }
        g_cfg.profiles.push_back(std::move(np));
        g_cfg.activeId = g_cfg.profiles.back().id;
        CfgApplyActive();
        CfgSave();
        CfgBroadcast();
        return;
    }
    if (c == L"profDel") {   /* 删除 (两步确认在前端); activeId 失效自动回落第一条 */
        std::wstring id = msg.S(L"id");
        if (id.empty()) {
            AiProfile* p = CfgActive();
            if (p) id = p->id;
        }
        for (size_t i = 0; i < g_cfg.profiles.size(); i++) {
            if (g_cfg.profiles[i].id != id) continue;
            g_cfg.profiles.erase(g_cfg.profiles.begin() + i);
            break;
        }
        CfgApplyActive();
        CfgSave();
        CfgBroadcast();
        return;
    }
    if (c == L"profActive") {   /* 切换当前档案 (切换是离散动作, 立即生效并持久化) */
        std::wstring id = msg.S(L"id");
        for (auto& p : g_cfg.profiles) {
            if (p.id != id) continue;
            g_cfg.activeId = id;
            break;
        }
        CfgApplyActive();
        CfgSave();
        CfgBroadcast();
        return;
    }
    if (c == L"profTest") {   /* 接口测试 (设置页「测试」钮): 用表单当前值实连一次 —
                                 未保存的编辑也算数 (测的就是用户敲进去的东西);
                                 密钥框留空 = 用已存密钥 (与 profSave 同口径, 明文不出宿主)。
                                 网络在工作线程跑 (UI 线程阻塞 = 面板冻结), 结果经
                                 g_msgwnd 投回 UI 线程推 testResult。 */
        std::wstring url = TrimW(msg.S(L"url")), key = TrimW(msg.S(L"key")),
                     model = TrimW(msg.S(L"model"));
        if (key.empty()) {
            const AiProfile* p = CfgActive();
            if (p) key = p->apiKey;
        }
        if (url.empty() || model.empty()) {
            WebToast(s, "请先填写接口地址与模型名称", XJS_PLUGIN_TOAST_WARN);
            return;
        }
        ConnTestJob* tj = new ConnTestJob{s, url, key, model};
        ConnTestTrack* tk = new ConnTestTrack();
        try {
            tk->th = std::thread([tj, tk]() {
                std::wstring m;
                bool ok = WebTestApiConn(tj->url, tj->key, tj->model, &m);
                ConnTestResult* r = new ConnTestResult{tj->s, ok, std::move(m)};
                delete tj;
                if (!PostMessageW(g_msgwnd, XJS_AI_TESTDONE, 0, (LPARAM)r)) delete r;
                InterlockedExchange(&tk->done, 1);   /* 出口旗标 (AiBridgeShutdown 宽限 join 用) */
            });
        } catch (...) {   /* 线程建不出 (内存压力): 自删任务, 不入表 */
            delete tk;
            delete tj;
            return;
        }
        AcquireSRWLockExclusive(&s_connLock);
        s_connTracks.push_back(tk);
        ReleaseSRWLockExclusive(&s_connLock);
        return;
    }
    if (c == L"agentCfg") {   /* Agent 行为设置 (「Agent」标签页): 整包写回 — 数值越界夹取
                                 (与 CfgLoad 同口径), 自定义指令截断 4000 字。保存后重建
                                 系统提示词 (样本条数措辞/自定义指令节), 再广播给全部会话。 */
        const Jv* v;
        auto rdN = [&](const wchar_t* k, int def) -> int {
            const Jv* x = msg.Get(k);
            return (x && x->t == 2) ? (int)x->num : def;
        };
        g_cfg.maxTurns = rdN(L"maxTurns", g_cfg.maxTurns);
        g_cfg.maxCtxMsgs = rdN(L"maxCtxMsgs", g_cfg.maxCtxMsgs);
        g_cfg.searchSample = rdN(L"searchSample", g_cfg.searchSample);
        g_cfg.readCapKB = rdN(L"readCapKB", g_cfg.readCapKB);
        g_cfg.cmdTimeoutSec = rdN(L"cmdTo", g_cfg.cmdTimeoutSec);
        g_cfg.httpTimeoutSec = rdN(L"httpTo", g_cfg.httpTimeoutSec);
        if ((v = msg.Get(L"notify")) != NULL && v->t == 1) g_cfg.notifyDone = v->b;
        if ((v = msg.Get(L"cardsOpen")) != NULL && v->t == 1) g_cfg.toolCardsOpen = v->b;
        if ((v = msg.Get(L"web")) != NULL && v->t == 1) g_cfg.webSearch = v->b;
        if ((v = msg.Get(L"acompact")) != NULL && v->t == 1) g_cfg.autoCompact = v->b;
        if ((v = msg.Get(L"instr")) != NULL && v->t == 3) g_cfg.customInstr = v->str;
        /* 夹取收口在 ai_core.cpp (与 CfgLoad 同一函数) */
        CfgClampAgent();
        CfgSave();
        BuildInstructions();   /* 提示词含样本条数措辞与自定义指令节, 变更后必须重建 */
        CfgBroadcast();
        return;
    }
    if (c == L"policy") {
        const Jv* v = msg.Get(L"v");
        if (v && v->t == 2 && v->num >= 0 && v->num <= 3) {
            g_cfg.filePolicy = (int)v->num;
            CfgSave();
            if (s->job) InterlockedExchange(&s->job->policy, g_cfg.filePolicy);
            CfgBroadcast();
        }
        return;
    }
    if (c == L"epolicy") {   /* 命令执行权限档 (0 禁用 2 询问 3 允许; 1 不是合法档) */
        const Jv* v = msg.Get(L"v");
        if (v && v->t == 2 && v->num >= 0 && v->num <= 3 && v->num != 1) {
            g_cfg.execPolicy = (int)v->num;
            CfgSave();
            if (s->job) InterlockedExchange(&s->job->execPolicy, g_cfg.execPolicy);
            CfgBroadcast();
        }
        return;
    }
    if (c == L"sync") {   /* 结果同步勾选: run_search 完成后把结果 ID 重置进发起窗口的列表。
                             持久落盘 + 在跑的作业即时跟进 (同 policy 的 live-update 口径),
                             下一次工具搜索起按新值同步。 */
        const Jv* v = msg.Get(L"v");
        if (v && v->t == 2) {
            g_cfg.syncResults = v->num != 0;
            CfgSave();
            if (s->job) {
                InterlockedExchange(&s->job->syncRes, g_cfg.syncResults ? 1 : 0);
                /* 指针也要原子换: worker 完成事件裸读该指针, 普通写与同值全局布防的
                   InterlockedExchangePointer 口径对齐 */
                InterlockedExchangePointer((volatile PVOID*)&s->job->syncWin,
                                           g_cfg.syncResults ? (PVOID)AgentWindowResultOf(s->tok) : NULL);
            }
            CfgBroadcast();
        }
        return;
    }
    if (c == L"execstmt") {   /* 卡片右键"执行语句": 重放该卡的查询, 完成事件把结果 ID
                                 推进窗口列表 (AgentManualExec 布防, 不占 UI 线程等完成)。
                                 语句取 C++ 会话份步骤 (权威原文), 不信 DOM。 */
        const Jv* gv = msg.Get(L"gi");
        const Jv* sv = msg.Get(L"si");
        if (gv && sv && gv->t == 2 && sv->t == 2) {
            int mi = (int)gv->num, si = (int)sv->num;
            if (mi >= 0 && mi < (int)s->msgs.size() && s->msgs[mi].role == 2 &&
                si >= 0 && si < (int)s->msgs[mi].steps.size() &&
                s->msgs[mi].steps[si].kind == 0) {
                const AiToolStep& st = s->msgs[mi].steps[si];
                std::wstring err = AgentManualExec(s->tok, st.mode, st.query, st.filter, st.scope);
                if (!err.empty())
                    WebToast(s, U8(err).c_str(), XJS_PLUGIN_TOAST_WARN);
                else
                    WebToast(s, "已执行, 结果将同步到窗口列表", XJS_PLUGIN_TOAST_SUCCESS);
            }
        }
        return;
    }
    if (c == L"pallow" || c == L"pdeny") {   /* 文件策略询问卡: 允许并继续 / 保持拒绝 (只碰文件卡, 不碰命令卡) */
        bool allow = c == L"pallow";
        if (allow) {
            g_cfg.filePolicy = 3;
            CfgSave();
            if (s->job) InterlockedExchange(&s->job->policy, 3);
            CfgBroadcast();
        }
        for (auto& m : s->msgs) {
            if (m.role != 2) continue;
            for (auto& st : m.steps) {
                /* kind 11=命令卡 13=file_op 卡: 都走 pendbar/eallow/edeny 挂起裁决通道 —
                   曾只排除 11, open_file 策略卡与 file_op 卡同屏时点策略「允许」把挂起卡
                   一起翻掉 = 常驻确认条消失, worker 无人放行, 询问挂起永不收场 */
                if (st.state == 4 && st.kind != 11 && st.kind != 13) {
                    st.state = 3;
                    st.err = allow ? L"已允许文件操作, 本次回答后生效" : L"用户保持拒绝";
                }
            }
        }
        WebTouch(s);
        WebSyncSession(s);
        return;
    }
    if (c == L"eallow" || c == L"edeny") {
        /* 命令执行确认卡: worker 正**挂起**在该调用上等裁决 (dsh approval 口径) —
           这里只落标志, 卡片状态 (执行中/失败) 由 worker 推进并经泵同步。
           一次只有一张询问卡 (挂起期间模型无法再发调用), 裸标志即可;
           作业已结束的旧卡点按钮 = 无收件人, 自然无效。execPolicy 档位不变
           (要"不再问"请用户自己切「允许」)。 */
        AiJob* aj = s->job;
        if (aj) {
            if (c == L"eallow") {
                EnterCriticalSection(&aj->cs);
                InterlockedExchange(&aj->execGrant, 1);
                LeaveCriticalSection(&aj->cs);
            } else {
                InterlockedExchange(&aj->execDeny, 1);
            }
        }
        return;
    }
    if (c == L"adj") {
        /* 待应用的调整: 用户逐项/全部 应用|忽略 (卡片按钮 → 这里 UI 线程执行宿主调用)。
         * 状态改在会话份步骤上 — 泵的步骤比对不含 adj 字段, 不会被 worker 镜像回写。
         * 窗口令牌应用时才解析 (提案只存名): 目标窗已关 = 该项 ✕ 失败, 不悬垂。 */
        const Jv* mv = msg.Get(L"mi");
        const Jv* sv = msg.Get(L"si");
        const Jv* iv = msg.Get(L"ii");
        std::wstring act = msg.S(L"act");
        if (!mv || mv->t != 2 || !sv || sv->t != 2 || !iv || iv->t != 2) return;
        int mi = (int)mv->num, si = (int)sv->num, ii = (int)iv->num;
        /* 前端发送前对动作名做了 toLowerCase (bindThread 的 .abtn 分发): applyAll→applyall,
         * 单项 apply/ignore 恰好本就小写 — 两套拼法都收, 大小写敏感比较曾把「全部应用」错成忽略 */
        bool all = (act == L"applyAll" || act == L"ignoreAll" ||
                    act == L"applyall" || act == L"ignoreall");
        bool doApply = (act == L"apply" || act == L"applyAll" || act == L"applyall");
        if (mi < 0 || mi >= (int)s->msgs.size()) return;
        AiMsg& cm = s->msgs[mi];
        if (cm.role != 2 || si < 0 || si >= (int)cm.steps.size()) return;
        AiToolStep& st = cm.steps[si];
        if (st.adj.items.empty()) return;
        for (int i = 0; i < (int)st.adj.items.size(); i++) {
            if (!all && i != ii) continue;
            AiAdjustItem& it = st.adj.items[i];
            if (it.state != 0) continue;   /* 已处理的项点旧按钮 = 无操作 (幂等防线) */
            if (!doApply) { it.state = 2; it.err.clear(); continue; }
            if (!g_host) { it.state = 3; it.err = L"宿主不可用"; continue; }
            std::wstring errw;
            int rc = XJS_PLUGIN_OK;
            if (st.adj.kind == 0) {
                if (!g_api.settingsSet) { it.state = 3; it.err = L"宿主不支持该操作"; continue; }
                long long tok = AgentUiWindowToken(st.adj.win, (long long)s->tok, &errw);
                if (!errw.empty()) { it.state = 3; it.err = errw; continue; }
                rc = g_api.settingsSet(g_ctx, (XjsWindowToken)tok, it.json.c_str());
            } else if (st.adj.kind == 1) {
                if (!g_api.globalSet) { it.state = 3; it.err = L"宿主不支持该操作"; continue; }
                rc = g_api.globalSet(g_ctx, it.json.c_str());
            } else if (st.adj.kind == 2) {
                if (!g_api.windowCmd) { it.state = 3; it.err = L"宿主不支持该操作"; continue; }
                long long tok = AgentUiWindowToken(st.adj.win, (long long)s->tok, &errw);
                if (!errw.empty()) { it.state = 3; it.err = errw; continue; }
                rc = g_api.windowCmd(g_ctx, (XjsWindowToken)tok, it.json.c_str());
            } else {   /* kind 3: 新建窗口 (json = "档案名|继承窗名") */
                if (!g_api.windowCreate) { it.state = 3; it.err = L"宿主不支持该操作"; continue; }
                std::wstring pj = W8(it.json.c_str());
                std::wstring profile = pj, inherit;
                size_t bar = pj.find(L'|');
                if (bar != std::wstring::npos) { profile = pj.substr(0, bar); inherit = pj.substr(bar + 1); }
                long long inh = AgentUiWindowToken(inherit, 0, &errw);
                if (!errw.empty()) { it.state = 3; it.err = errw; continue; }
                XjsWindowToken tokOut = 0;
                rc = g_api.windowCreate(g_ctx, (XjsWindowToken)inh,
                                        profile.empty() ? NULL : U8(profile).c_str(), &tokOut);
            }
            if (rc == XJS_PLUGIN_OK) { it.state = 1; it.err.clear(); }
            else { it.state = 3; it.err = AgentApiErrText(rc); }
        }
        WebTouch(s);
        WebSyncSession(s);   /* 即时重推 msgs (卡片按钮态刷新); 同 pallow 口径 */
        SessSaveConv(s);     /* 当前会话落盘 (HistUpsert 内含会话文件+索引) */
        return;
    }
    if (c == L"retry") {   /* 重试本轮: 截断到该轮提问之前再重发 (提问由 SendCurrent 重挂;
                              提问之后的工具卡片与回答一并丢弃 — 与参考实现 retryAiTurn 同语义) */
        if (s->sending) return;
        int lastA = -1, lastU = -1;
        for (int i = (int)s->msgs.size() - 1; i >= 0; i--)
            if (s->msgs[i].role == 1) { lastA = i; break; }
        if (lastA <= 0) return;
        for (int i = lastA - 1; i >= 0; i--)
            if (s->msgs[i].role == 0) { lastU = i; break; }
        if (lastU < 0) return;
        std::vector<AiAttach> atts = s->msgs[lastU].atts;   /* 重跑同一条提问: 附件原样带上 */
        std::wstring prompt = s->msgs[lastU].text;
        s->msgs.resize(lastU);
        SessRebuildSampleSeen(s);   /* 被重跑轮次提交过的 ID 退出会话去重缓存 */
        SendCurrent(s, prompt, &atts);
        return;
    }
    if (c == L"delturn") {   /* 用户手动删除一轮问答 (提问 + 其后全部回复, 含工具卡片组):
                                真正从 s->msgs 移除 = 后续请求的上下文同步精简;
                                二次确认在前端 (悬停删除钮两步确认), 这里只守发送中的闸 */
        if (s->sending) { WebToast(s, "回答进行中, 请先停止或等完成后再删除", XJS_PLUGIN_TOAST_WARN); return; }
        const Jv* iv = msg.Get(L"mi");
        int mi = (iv && iv->t == 2) ? (int)iv->num : -1;
        if (mi < 0 || mi >= (int)s->msgs.size() || s->msgs[mi].role != 0) return;
        int end = mi + 1;
        while (end < (int)s->msgs.size() && s->msgs[end].role != 0) end++;
        s->msgs.erase(s->msgs.begin() + mi, s->msgs.begin() + end);
        s->ckpt.clear();   /* 检查点覆盖的前缀已被删, 失效 (重算一次, 不落盘) */
        s->ckptCovered = 0;
        SessRebuildSampleSeen(s);   /* 被删轮次提交过的 ID 退出会话去重缓存 */
        if (s->stepBase > (int)s->msgs.size()) s->stepBase = (int)s->msgs.size();
        if (s->msgs.empty()) {
            /* 删光 = 会话一并移出历史: SessSaveConv 对空会话跳过, 不删则旧内容残留索引,
               重开面板被删的问答又回来 — 与侧栏"删除对话"同口径 */
            HistRemove(s->curId);
            s->curId = 0;
        }
        else {
            SessSaveConv(s);   /* 先落盘修剪后的对话 (HistUpsert 内含会话文件+索引) */
        }
        WebTouch(s);
        WebSyncSession(s);
        WebSyncHist();
        return;
    }
    if (c == L"new") {
        SessDetachJob(s);   /* 发送中换会话: 在跑作业移交孤儿表 (照常收尾会把残段/检查点灌进新会话) */
        SessSaveConv(s);
        s->msgs.clear();
        s->usageHas = false;
        s->uPrompt = s->uCompletion = s->uTotal = s->uCacheHit = s->uCacheWrite = 0;
        s->uLastPrompt = s->uLastCompletion = s->uLastCacheHit = 0;
        s->uTokPerSec = 0;
        s->stepBase = 0;
        s->curId = 0;
        s->ckpt.clear();   /* 新会话无历史, 检查点一并清 */
        s->ckptCovered = 0;
        SessRebuildSampleSeen(s);   /* 新会话无记录 = 会话级去重缓存清空 */
        WebTouch(s);
        WebSyncSession(s);
        WebSyncHist();   /* 保存后的当前对话可能新进历史 */
        return;
    }
    if (c == L"load") {
        unsigned long long id = (unsigned long long)(msg.Get(L"id") ? msg.Get(L"id")->num : 0);
        AiConv conv;
        if (!HistGet(id, conv)) return;   /* 按需读取: 会话正文此刻才从自己的文件载入 */
        SessDetachJob(s);   /* 发送中换会话: 在跑作业移交孤儿表 (照常收尾会污染被载入的会话文件) */
        SessSaveConv(s);
        s->msgs = std::move(conv.msgs);
        s->stepBase = (int)s->msgs.size();   /* 恢复的历史卡片不参与任何在途作业的步骤同步 */
        s->ckpt.clear();   /* 换会话: 检查点属旧对话 (不落盘, 新会话按需重算) */
        s->ckptCovered = 0;
        s->usageHas = false;
        s->uPrompt = s->uCompletion = s->uTotal = s->uCacheHit = s->uCacheWrite = 0;
        s->uLastPrompt = s->uLastCompletion = s->uLastCacheHit = 0;
        s->uTokPerSec = 0;
        s->curId = conv.id;
        SessRebuildSampleSeen(s);   /* 打开会话: 从聊天记录恢复会话级去重缓存 (已提交过的 ID) */
        WebTouch(s);
        WebSyncSession(s);
        WebSyncHist();
        return;
    }
    if (c == L"del") {
        unsigned long long id = (unsigned long long)(msg.Get(L"id") ? msg.Get(L"id")->num : 0);
        HistRemove(id);   /* 正文文件 + 索引条目一并删除 */
        if (s->curId == id) {
            SessDetachJob(s);   /* 删的是当前会话: 在跑作业移交孤儿表 (否则收尾 HistUpsert 凭空造出幽灵会话) */
            s->curId = 0; s->msgs.clear(); s->sampleSeen.clear(); s->ckpt.clear(); s->ckptCovered = 0;
            WebTouch(s); WebSyncSession(s);
        }
        WebSyncHist();
        return;
    }
    if (c == L"clearHist") {
        SessDetachJob(s);   /* 全部会话已删: 在跑作业一并孤儿化 (同 del 当前会话口径) */
        HistClearAll();   /* 每个会话的正文文件 + 索引一并清掉 */
        s->curId = 0;
        s->msgs.clear();
        s->sampleSeen.clear();   /* 全部会话已删, 会话级去重缓存一并清 */
        s->ckpt.clear();
        s->ckptCovered = 0;
        s->usageHas = false;
        s->uPrompt = s->uCompletion = s->uTotal = s->uCacheHit = s->uCacheWrite = 0;
        s->uLastPrompt = s->uLastCompletion = s->uLastCacheHit = 0;
        s->uTokPerSec = 0;
        WebTouch(s);
        WebSyncSession(s);
        WebSyncHist();
        return;
    }
    if (c == L"copy") {
        const Jv* t = msg.Get(L"text");
        if (t && t->t == 3 && g_host && !t->str.empty())
            g_host->ClipboardSetText(g_ctx, U8(t->str).c_str());
        return;
    }
    if (c == L"openurl") {
        const Jv* u = msg.Get(L"href");
        if (u && u->t == 3 &&
            (u->str.rfind(L"http://", 0) == 0 || u->str.rfind(L"https://", 0) == 0))
            ShellExecuteW(NULL, L"open", u->str.c_str(), NULL, NULL, SW_SHOWNORMAL);
        return;
    }
    /* ---- 可点击交互 (用户点回答里的搜索卡片/文件路径) ----
       search/searchfill = 搜索卡片: 置入搜索词 (+可选切换搜索模式), execute 区分是否立即执行;
       open/reveal = 文件路径: 索引内走宿主 OpenFile (打开行为/资源管理器定位), 索引外插件自开;
       copypath = 复制路径清单里的一条。全部用户主动点击, 不受 filePolicy 门 (那是 AI 自主工具的闸)。 */
    if (c == L"search" || c == L"searchfill") {
        std::wstring text = TrimW(msg.S(L"text"));
        std::wstring mode = TrimW(msg.S(L"mode"));
        if (text.empty() && mode.empty()) return;
        if (!g_host) return;
        int rc = g_host->SearchSetText(g_ctx, s->tok, U8(text).c_str(),
                                       mode.empty() ? NULL : U8(mode).c_str(),
                                       c == L"search" ? 1 : 0);
        if (rc == XJS_PLUGIN_ERR_ARG) {
            WebToast(s, U8(L"未知搜索模式 (" + mode + L"), 已忽略").c_str(), XJS_PLUGIN_TOAST_WARN);
        }
        else if (rc != XJS_PLUGIN_OK)
            WebToast(s, "搜索窗口不可用 (已关闭?)", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    /* 文件动作: 新协议 = 引擎 FileId (模型只输出 ID, 程序按 ID 取路径 — 2026-09-25 用户口径);
     * path 参数 = 旧历史消息里的路径版链接, 继续受理 (载入的历史不重排)。 */
    if (c == L"open" || c == L"reveal") {
        bool isReveal = c == L"reveal";
        xjs_engine* eng = xjs_GetDefaultEngine();
        std::wstring path = TrimW(msg.S(L"path"));
        const Jv* idv = msg.Get(L"id");
        bool hasIdParam = idv != NULL;
        int fid = -1;
        if (idv && idv->t == 2) fid = (int)idv->num;
        else if (!path.empty()) {
            /* 链接带路径: 过解析梯子 (more 向后并 → 整串 → 空格回退, 取最长存在者);
             * ≥0=索引命中给 fid 走宿主 OpenFile; -1=索引外但文件系统存在, path 已定为可用路径;
             * -2=全不中, path 保持原文走下方 ShellExecute 失败提示 */
            int rf = ResolveClickablePath(eng, path, msg.S(L"more"), &path);
            if (rf >= 0) fid = rf;
        }
        int rc = (fid >= 0 && g_host) ? g_host->OpenFile(g_ctx, s->tok, fid, isReveal ? 1 : 0)
                                      : XJS_PLUGIN_ERR_NOTFOUND;
        if (rc != XJS_PLUGIN_OK) {
            if (fid >= 0) {   /* ID 命中但打开失败: 按 ID 反查真路径自理 */
                const char* p = eng ? xjs_db_GetPath(eng, fid) : NULL;
                if (p) path = W8(p);
            }
            if (path.empty()) {
                /* 两类失败分开说: 参数里根本没有有效数字 = 链接本身无效;
                 * 数字有效但库里查无此 ID = 索引重建后 ID 已变 (ID 引用的固有限制) */
                if (hasIdParam && fid < 0)
                    WebToast(s, "链接无效: 没有有效的文件 ID", XJS_PLUGIN_TOAST_WARN);
                else
                    WebToast(s, "文件 ID 已失效 (索引重建后 ID 会变化), 请让 AI 重新搜索这个文件",
                             XJS_PLUGIN_TOAST_WARN);
                return;
            }
            /* 未索引/窗口失效: 插件自开 (SDK 契约: 非索引路径自理) */
            HINSTANCE r = isReveal
                ? ShellExecuteW(NULL, L"open", L"explorer.exe",
                                (L"/select,\"" + path + L"\"").c_str(), NULL, SW_SHOWNORMAL)
                : ShellExecuteW(NULL, L"open", path.c_str(), NULL, NULL, SW_SHOWNORMAL);
            if ((INT_PTR)r <= 32)
                WebToast(s, "打开失败: 路径不存在或无法访问", XJS_PLUGIN_TOAST_WARN);
        }
        return;
    }
    if (c == L"copypath") {
        const Jv* t = msg.Get(L"path");
        std::wstring path = (t && t->t == 3) ? TrimW(t->str) : L"";
        const Jv* idv = msg.Get(L"id");
        if (idv && idv->t == 2) {   /* ID 版: 程序自取真实路径 */
            xjs_engine* eng = xjs_GetDefaultEngine();
            const char* p = eng ? xjs_db_GetPath(eng, (int)idv->num) : NULL;
            if (p) path = W8(p);
        }
        else if (!path.empty())
            ResolveClickablePath(xjs_GetDefaultEngine(), path, msg.S(L"more"), &path);   /* 全不中(-2) = 照抄原文复制 */
        if (!path.empty() && g_host)
            g_host->ClipboardSetText(g_ctx, U8(path).c_str());
        return;
    }
}

void WebConnTestDone(void* result) {
    ConnTestResult* r = (ConnTestResult*)result;
    if (!r) return;
    AiSess* s = r->s;
    if (s && s->inUse && QtPanelActive(s))
        QtPanelTestResult(s, r->ok, U8(r->msg).c_str());
    delete r;
}
