#pragma once

#include <QString>
#include <QVector>

struct xjs_engine;   /* 引擎句柄（全局命名空间；本头只借指针） */

namespace xjs {

class XjsHostWindow;

/* 宿主搜索窗实例表的唯一 owner。
   构造时 Add、析构时 Remove；只做指针登记与只读查询，不持窗口生命周期。 */
class HostWindowRegistry {
public:
    static HostWindowRegistry& Instance();

    void Add(XjsHostWindow* window);
    void Remove(XjsHostWindow* window);

    /* 返回快照：调用方遍历期间窗可能被 close/delete，不能暴露内部 vector。 */
    QVector<XjsHostWindow*> All() const;
    XjsHostWindow* Main() const;
    XjsHostWindow* ByProfileId(const QString& id) const;
    void UpdateAll();

    /* 引擎写队列落库后广播：评分/别名/词典写进库，各窗行缓存里的 alias/rating
       可能已过期，必须清缓存再重绘（参照现有版 XjsInvalidateAllLists）；
       评分还会让引擎结果重排，同时按文件ID把各窗选中/焦点/滚动归位。 */
    void BroadcastWritesLanded();

    /* 全部窗口当前搜索待渲染图标之和（设置-性能页）。 */
    int PendingSearchIcons() const;

    /* 新档案的“上一次搜索词”种子 = 主窗当前词。 */
    QString MainSearchText() const;

    /* 索引重建后旧 fileId 全部作废：遍历实例表清空每窗结果与选中态。 */
    void ResetAfterIndexRebuild();

    /* 退出前关掉除 keep 外的全部宿主窗并立即处理 DeferredDelete。
       共享数据库的结果对象必须先于 App 引擎销毁；close() 走独立窗的
       accept + WA_DeleteOnClose，发送延迟删除后不留半销毁窗。 */
    void CloseSecondary(XjsHostWindow* keep);

    /* 文件同步逐条变化（XJS_EVENT_SYNC_AFTER）：引擎级回调只有一份，主引擎创建时
       安装一次；同步线程只做一次排队，UI 线程再广播给每个宿主窗（窗口按自己的
       查询口径决定重收行还是重跑范围查询）。 */
    static void InstallSyncAfter(xjs_engine* engine);
    void BroadcastSyncAfter(const QString& json);

    /* 盘变化监视（XJS_EVENT_SYNC_PARTITION_ADDED=18 / REMOVED=17）：同样只在主引擎
       创建时安装一次；引擎同步线程只排队，UI 线程再交给主窗按设置页策略处理
       （删索引 / 扫单盘）。共享窗不重复执行，避免一次插拔扫多遍。 */
    static void InstallDriveWatch(xjs_engine* engine);
    void BroadcastDriveChange(int kind, const QString& drive);

private:
    QVector<XjsHostWindow*> m_windows;
};

} // namespace xjs
