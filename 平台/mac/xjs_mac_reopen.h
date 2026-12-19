#pragma once

/* 安装 NSApplicationDelegate 的 applicationShouldHandleReopen:hasVisibleWindows:
   钩子。macOS 在“应用已经 active、但一个窗口都没露出来”时点 Dock 图标只发这个
   回调，不发 QEvent::ApplicationActivate；Qt 默认不会还原被 hide() 的 QWidget。
   回调只在 hasVisibleWindows == NO 时触发，设置窗/商城窗开着时不会抢焦点。 */
void InstallMacReopenHandler(void (*callback)());
