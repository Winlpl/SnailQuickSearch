/*
 * api_gif.h — GIF 录屏两个工具的对外接缝
 * ============================================================================
 * 实现在 api_gif.cpp: GIF89a 流式编码器 (逐帧局部调色板 / median-cut / LZW) 与
 * 单会话录制线程各归其位; 本头只暴露给操作表和生命周期回调的三个入口。
 *
 * 抓帧复用 mcp_service.cpp 的 GrabWindowBitmap (截图降级直抓那条
 * PrintWindow(PW_RENDERFULLCONTENT) 后台取 DIB 的路径): 录制线程自己抓、
 * 自己缩放量化编码, 不经 UI 线程、不激活窗口、不抢前台焦点、不临时亮窗。
 *
 * 与截图工具的分工: 截图回 base64 (shot=1), GIF 恒回文件路径, 绝不内嵌。
 */
#ifndef XJS_MCP_API_GIF_H
#define XJS_MCP_API_GIF_H

#include <string>

struct Args;   /* 定义在 api_common.h */

/* OpFn 形状: 返回 HTTP 状态码, out = JSON 值原文, err = 失败原因 */
int  GifStart(const Args& a, std::string* out, std::string* err);
int  GifStop(const Args& a, std::string* out, std::string* err);

/* 插件被禁用 / 卸载 / 宿主退出路径上强制收尾: 停采集 + 补 trailer + 关文件。
   无进行中会话时是空操作, 可重复调用。落盘文件必须始终有效。 */
void GifForceFinish();

/* Init (含重新启用) 时清掉上一轮强制收尾的停用标记 */
void GifAllowStart();

#endif /* XJS_MCP_API_GIF_H */
