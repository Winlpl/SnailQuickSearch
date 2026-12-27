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
/* 回归设施（--grab-ai 抓帧）：载入最近一条历史会话，不改写会话内容。 */
void QtPanelDevLoadLatest(AiSess* s);
/* 回归设施（--grab-ai mm-<kind> 抓帧）：把一张示例 mermaid 图表插到对话顶部，不改会话数据。 */
void QtPanelDevShowMermaid(AiSess* s, const char* kind);
/* 回归设施（--grab-ai tools 抓帧）：展开当前会话全部过程/工具卡与明细，不改配置。 */
void QtPanelDevExpandTools(AiSess* s);
bool QtPanelActive(const AiSess* s);
