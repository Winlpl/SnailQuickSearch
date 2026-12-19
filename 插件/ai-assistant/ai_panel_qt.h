#pragma once
/*
 * ai_panel_qt.h — AI 助手原生 Qt 面板（第一方插件，不走 WebView2）
 *
 * 宿主在 preview body 里给每个 XjsWindowToken 一个 QWidget 容器（panel.widget），
 * 插件把整棵 Qt 控件树挂进去。对话状态仍按 AiSess 走，一个窗口一个会话；
 * 所有函数必须在 UI 线程调用。
 */
struct AiSess;

void QtPanelCreate(AiSess* s);
void QtPanelDestroy(AiSess* s);
void QtPanelSync(AiSess* s);
void QtPanelApplySkin(AiSess* s);
void QtPanelToast(AiSess* s, const char* utf8, int kind);
void QtPanelTestResult(AiSess* s, bool ok, const char* utf8);
bool QtPanelActive(const AiSess* s);
