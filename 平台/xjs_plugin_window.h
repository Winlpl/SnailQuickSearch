/*
 * xjs_plugin_window.h — 插件自建窗口的发现/token 查找桥（Qt 版宿主）
 *
 * 只在 UI 线程使用。插件窗口由 插件/公共/xjs_plugin_window.h 的 xjsp::Window 创建，
 * 构造时在自己的 QWidget 上写两个动态属性：
 *   xjsPluginId    插件标识（"space-map" 等）
 *   xjsPluginTitle 界面标题
 * 本模块按 QApplication::topLevelWidgets 扫描这两个属性；token 由插件窗口基类签发
 * （带插件 id 前缀），宿主只转抄/查找，不自己生成 token。
 * 不注册、不持有窗口指针的长期引用：每次调用现扫，窗口关了自然消失。
 */
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

class QWidget;

namespace XjsPluginWindowBridge {

/* 插件窗口快照。visibleOnly = 只列当前可见窗口。 */
QJsonArray ListJson(bool visibleOnly);

/* token → 窗口；找不到返回 nullptr。 */
QWidget* Find(const QString& token);

}   // namespace XjsPluginWindowBridge
