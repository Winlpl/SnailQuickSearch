#pragma once
/*
 * xjs_search_run_state.h — 一轮搜索的提交/在途状态
 *
 * 【为什么单独成类】搜索是否在跑、当前指纹、上一次成功提交的查询键、字段未开启
 *   造成的空结果态，原来散在宿主里靠一组 bool/int 各自维护。任何一条提前返回
 *   （引擎未就绪/加载中/扫描中/字段没开/提交失败）漏清其中一个，就会出现
 *   “旧指纹被当成本轮完成”或“下一次收口以为已经搜过而不再搜”。这里把
 *   “有效提交”与“在途”收成一对不变量：
 *     - Begin(): 有指纹、有查询键、valid=true、running=true
 *     - Invalidate(): 保留旧指纹供状态栏判断，但本轮不再可信、也不在途
 *   定时器、引擎调用、界面刷新仍由宿主执行。
 *
 * 【边界】不碰 QWidget、不碰引擎、不调 update()、不落配置。
 */
#include <QString>

namespace xjs {

class SearchRunState {
public:
    /* 加载中/扫描中/提交失败：屏幕结果不再代表一次有效提交。 */
    void Invalidate();
    /* 只把“上一次提交”判为不可信；引擎未就绪时宿主原本也不动在途标记。 */
    void InvalidateLastQuery() { m_valid = false; }
    /* 只停“在途”标记，不改上一次提交是否有效（插件接管、空词不显示全部等路径）。 */
    void StopRunning();
    void ClearFingerprint() { m_fingerprint = -1; }
    /* 已成功向引擎提交一轮查询；fieldBlocked 由调用方按原路径清除。 */
    void Begin(int fingerprint, const QString& key);
    /* Lua 执行型单发：只记指纹与在途，不更新“上一次查询键”的有效性。 */
    void BeginLua(int fingerprint);
    /* 本轮正常完成：指纹保留，供状态栏与图标闸门继续使用。 */
    void Finish();
    /* 字段未开启：结果被清空，且不允许同步刷新回填旧结果。 */
    void BlockOnField();
    void ClearFieldBlock();

    bool Running() const { return m_running; }
    bool FieldBlocked() const { return m_fieldBlocked; }
    bool Matches(int fingerprint) const { return fingerprint == m_fingerprint; }
    int Fingerprint() const { return m_fingerprint; }
    /* 上一次提交是否有效，且查询键与这次完全相同（用于收口时避免同查询重跑）。 */
    bool SameAsLast(const QString& key) const { return m_valid && key == m_lastKey; }

private:
    int     m_fingerprint = -1;
    QString m_lastKey;
    bool    m_valid = false;        /* 上一次提交确实成功，结果可信 */
    bool    m_running = false;      /* 本轮查询在途 */
    bool    m_fieldBlocked = false; /* 字段未开启造成的空结果态 */
};

/* 扫描监视拍：见过扫描态 / 未见扫描态的等待拍数。
   宿主只按 Step 决定刷新、继续等还是停表补首搜。 */
class ScanWatchState {
public:
    enum class Step {
        Scanning,     /* 仍在扫描：刷新进度 */
        WaitNoScan,   /* 尚未见过扫描态：继续等下一拍 */
        StartSearch   /* 扫描结束/已过等待窗：停表并补一次首搜 */
    };

    Step Observe(bool scanning);
    /* WatchScan 入口只记“见过扫描态”，不动未见态的等待拍数。 */
    void NoteScanning(bool scanning);

private:
    bool m_seen = false;
    int  m_wait = 0;
};

}   // namespace xjs
