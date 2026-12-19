/*
 * xjs_plugin_host.cpp — PluginHost 公共 facade（组装入口 + 端口注入）
 *
 * 实现已按域拆到同目录：
 *   xjs_plugin_runtime.cpp    进程级状态 + 共享工具 + 宿主表组装
 *   xjs_plugin_lifecycle.cpp  清单扫描 / 加载卸载 / 启用表
 *   xjs_plugin_catalog.cpp    只读目录投影
 *   xjs_plugin_dispatch.cpp   命令 / 菜单 / 输入 / 预览 / 面板 / 事件
 *   xjs_plugin_api_*.cpp      按域的宿主函数表
 *
 * 本文件只保留“单例 + 端口注入 + 启动态查询”，不再持有任何插件状态。
 */
#include "xjs_plugin_host.h"
#include "xjs_plugin_runtime.h"

namespace xjs {

PluginHost::PluginHost() = default;
PluginHost::~PluginHost() = default;

PluginHost& PluginHost::Instance() {
    static PluginHost host;
    return host;
}

void PluginHost::SetDialogPort(IPluginDialogPort* port) {
    Runtime().SetDialogPort(port);
}

void PluginHost::SetWindowPort(IPluginWindowPort* port) {
    Runtime().SetWindowPort(port);
}

bool PluginHost::Started() const {
    return Runtime().Started();
}

bool PluginHost::NativeSupported() const {
    return true;
}

} // namespace xjs
