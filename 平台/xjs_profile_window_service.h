#pragma once

#include <QRect>
#include <QString>
#include <QStringList>

class QWidget;

namespace xjs {

class XjsHostWindow;

/* 档案窗生命周期唯一入口：新档案 id、新窗口构造、档案矩形夹取、快速启动三态，
   以及已有档案的打开/切换/改名/删除。宿主只保留同名接口转发。 */
class ProfileWindowService {
public:
    static ProfileWindowService& Instance();

    QString NewProfileId();
    /* 新建窗口默认共享主引擎的数据库（一个进程一份库），只为该窗建自己的结果对象；
       sharedEngine=false 仅保留给需要独立库副本的开发/回归设施。 */
    XjsHostWindow* SpawnNew(QWidget* anchor, bool sharedEngine = true);
    XjsHostWindow* Spawn(const QString& id, QWidget* anchor, bool fresh = false,
                         bool sharedEngine = true);
    XjsHostWindow* ResolveQuickLaunch(XjsHostWindow* self, bool* existed);
    /* 主窗唯一入口：主窗已存在就返回它，已被销毁（关闭即销毁口径）就按主档案重建一扇。
       托盘「恢复」、插件 ShowMainWindow 等所有“把主窗弄出来”的路径都走这里，
       禁止再捕获某个窗口实例（窗口销毁后就是悬垂指针）。 */
    XjsHostWindow* MainOrCreate();

    bool IsOpen(int idx) const;
    void Open(int idx);
    bool Rename(int idx, const QString& rawName, QString* err);
    bool Remove(int idx);
    /* 只摘档案记录（卸热键/清私有模式/落盘），不碰已打开的窗口；URL 临时窗关闭用。 */
    bool RemoveRecord(int idx);

    /* 档案只读查询：窗口管理页、通用页下拉与删档文案共用同一份数据规则。 */
    QStringList Names() const;
    int IndexOfId(const QString& id) const;
    int HotkeyMod(int idx) const;
    int HotkeyVk(int idx) const;
    int PrivateModeCount(const QString& winName) const;

    /* 档案矩形校验：屏幕校验 + 工作区夹取；无有效屏/尺寸过小回空矩形。 */
    static QRect FitProfileRect(const QRect& rc);

private:
    ProfileWindowService() = default;
};

} // namespace xjs
