#pragma once
/*
 * xjs_mode_menu_snapshot.h — 搜索模式菜单打开时的行快照
 *
 * 【为什么单独成类】模式菜单的自定义模式行和插件模式行都带“✎ / ✕ / 接管执行”
 *   命令；菜单命令回来时只能靠打开菜单那一刻的下标定位。若直接拿当前全局模式表
 *   或插件清单的下标，菜单开着时用户/插件改表，命令就会落到别的模式上。这里把
 *   “打开时快照 + 下标访问 + 菜单段上限 100”收在一起，宿主只负责建菜单项和执行业务。
 *
 * 【边界】不包含菜单 UI、不查全局表、不执行搜索；自定义模式的过滤/适用窗口判断
 *   仍由宿主做，类只接受已经决定要上菜单的条目。
 */
#include <QString>
#include <QVector>

#include "xjs_plugin_ui_types.h"

namespace xjs {

class ModeMenuSnapshot {
public:
    /* 菜单 ID 段宽固定 100（CmodeBase / PluginModeBase 各占一段）；快照也按 100 截断，
       保证“菜单行下标”永远落在对应命令段内。 */
    static constexpr int kMaxEntries = 100;

    void Reset() {
        m_customIds.clear();
        m_plugins.clear();
    }

    int AddCustom(const QString& id) {
        if (m_customIds.size() >= kMaxEntries) return -1;
        m_customIds.push_back(id);
        return m_customIds.size() - 1;
    }

    int AddPlugin(const PluginModeInfo& mode) {
        if (m_plugins.size() >= kMaxEntries) return -1;
        m_plugins.push_back(mode);
        return m_plugins.size() - 1;
    }

    int CustomCount() const { return m_customIds.size(); }
    bool HasCustom(int idx) const { return idx >= 0 && idx < m_customIds.size(); }
    QString CustomId(int idx) const { return HasCustom(idx) ? m_customIds.at(idx) : QString(); }

    int PluginCount() const { return m_plugins.size(); }
    const PluginModeInfo* Plugin(int idx) const {
        return (idx >= 0 && idx < m_plugins.size()) ? &m_plugins.at(idx) : nullptr;
    }

private:
    QVector<QString> m_customIds;      /* 自定义模式 id，下标 = CmodeBase 段内偏移 */
    QVector<PluginModeInfo> m_plugins;  /* 插件模式快照，下标 = PluginModeBase 段内偏移 */
};

}   // namespace xjs
