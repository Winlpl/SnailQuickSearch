#pragma once
/*
 * xjs_window_token_registry.h — 插件窗口令牌的进程内注册表
 *
 * 令牌是给插件看的“不透明句柄”，不是宿主对象地址。宿主窗创建时登记，
 * 销毁时注销；插件宿主只按令牌查窗口，拿不到裸指针，也不会因为窗口销毁
 * 后继续持有旧地址而误用。
 */
#include <QHash>
#include <QMutex>

#include "xjs_plugin_sdk.h"

namespace xjs {

class WindowTokenRegistry {
public:
    static WindowTokenRegistry& Instance();

    XjsWindowToken Add(void* window);
    void Remove(XjsWindowToken token);
    void* Find(XjsWindowToken token) const;

private:
    WindowTokenRegistry() = default;
    mutable QMutex m_mutex;
    QHash<XjsWindowToken, void*> m_windows;
    XjsWindowToken m_next = 1;
};

} // namespace xjs
