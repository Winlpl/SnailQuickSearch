#pragma once
/*
 * xjs_plugin_types.h — 插件宿主内部数据类型（只在 平台/xjs_plugin_*.cpp 之间共享）
 *
 * 【边界】
 *   公共 facade 仍是 xjs_plugin_host.h；界面/插件不 include 本文件。
 *   这里只放“插件条目 + 每窗面板会话 + 预览会话”三个内部状态类型，
 *   不放任何宿主 API 回调，也不放窗口/界面类型。
 */
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLibrary>
#include <QMutex>
#include <QPoint>
#include <QString>
#include <QVector>

#include <atomic>

#include "xjs_plugin_host.h"
#include "xjs_plugin_sdk.h"
#include "xjs_sidebar_model.h"

/* 插件身份：宿主分配、原样回传；插件不得解引用。契约类型是全局 C ABI，
   所以本定义留在全局命名空间，不能跟着宿主代码进 xjs。 */
struct XjsPluginCtx {
    void* entry = nullptr;
};

namespace xjs {

/* 一个清单项在宿主内的全部状态。生命周期（加载/卸载）与只读目录投影
   都读写同一个对象；禁止在别处再建第二份插件状态。 */
struct PluginEntry {
    QString id;
    QString dir;
    QString dllPath;
    QString dataDir;
    QString name;
    QString version;
    QString author;
    QString desc;
    QString type;
    QString error;
    int abi = 0;
    bool enabled = false;
    /* loaded 会被插件后台线程在 ApiDataWatch → EntryOfCtx 里读取，必须原子。
       UI 线程卸载插件时先 loaded=false，使后台迟到的订阅登记被拒绝/回收。 */
    std::atomic<bool> loaded{false};
    bool retained = false;       /* 禁用后 DLL 仍驻留（带原生子窗的插件，退出时统一 Shutdown） */
    bool panelSeen = false;      /* 本进程曾打开过接管面板：环境/子窗可能仍留有异步回调 */
    bool manifestOk = false;
    bool official = false;       /* 插件目录通过内置公钥的 Ed25519 官方签名校验 */
    bool staticPlugin = false;   /* 清单未写“动态库”：纯声明式插件，不加载 DLL */
    QJsonObject manifest;
    QJsonArray configSchema;
    QJsonObject configDefaults;
    QJsonObject configValues;
    QJsonArray capabilities;
    QVector<PluginIconInfo> categoryIcons;   /* 清单「分类图标」，文件路径已归一 */
    QJsonArray sidebar;          /* sidebar.set 推来的动态分组（全量替换） */
    bool sidebarSet = false;
    QLibrary* lib = nullptr;
    XjsPluginCtx* ctx = nullptr;
    XjsPluginInfo* info = nullptr;
    QMutex cfgMutex;
    std::atomic<unsigned int> subscribeMask{0};

    /* 固定导出 */
    const XjsPluginInfo* (XJS_PLUGIN_CALL *fnGetInfo)() = nullptr;
    int (XJS_PLUGIN_CALL *fnInit)(XjsPluginCtx*, const XjsPluginHost*) = nullptr;
    void (XJS_PLUGIN_CALL *fnShutdown)(XjsPluginCtx*) = nullptr;
    /* 可选导出 */
    void (XJS_PLUGIN_CALL *fnOnDisabled)(XjsPluginCtx*) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnHostGone)(XjsPluginCtx*) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnConfigChanged)(XjsPluginCtx*, const char*) = nullptr;
    int (XJS_PLUGIN_CALL *fnDynamicConfig)(XjsPluginCtx*, const char*, char*, int) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnPluginMessage)(XjsPluginCtx*, const char*, const char*,
                                             char*, int) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnCommand)(XjsPluginCtx*, const char*, XjsWindowToken,
                                        const int*, int, int) = nullptr;
    int (XJS_PLUGIN_CALL *fnBuildMenu)(XjsPluginCtx*, const char*, XjsWindowToken,
                                       const int*, int, const char*, char*, int) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnSearchMode)(XjsPluginCtx*, const char*, XjsWindowToken,
                                          const char*) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnInput)(XjsPluginCtx*, XjsWindowToken, const char*) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnPreview)(XjsPluginCtx*, int, XjsWindowToken, int) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnEvent)(XjsPluginCtx*, int, XjsWindowToken, void*) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnPanelEvent)(XjsPluginCtx*, XjsWindowToken,
                                           const XjsPanelEvent*) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnTagRequest)(XjsPluginCtx*, const char*, char*, int) = nullptr;
    void (XJS_PLUGIN_CALL *fnOnDrop)(XjsPluginCtx*, const char*, XjsWindowToken,
                                     const char*, const char*) = nullptr;
    int (XJS_PLUGIN_CALL *fnOnOpenRequest)(XjsPluginCtx*, XjsWindowToken, const char*) = nullptr;
    /* list.paint 绘制回调：插件 Init 经 SetCallback 注册；禁用/卸载时清空（防悬垂函数指针）。 */
    XjsListPaintCb fnListPaint = nullptr;
    void* listPaintUser = nullptr;
    /* list.paint.input 交互事件回调（同上，禁用/卸载清空） */
    XjsListInputCb fnListInput = nullptr;
    void* listInputUser = nullptr;

    QJsonObject ConfigCopy() {
        QMutexLocker lock(&cfgMutex);
        return configValues;
    }
    void SetConfig(const QJsonObject& v) {
        QMutexLocker lock(&cfgMutex);
        configValues = v;
    }
};

/* 每窗最多一个接管面板的插件（SDK v4 Panel* 的生命周期按窗口算）。
   owner 用 Entry 指针而不是 ctx：关闭后迟到的投递一律拒绝。 */
struct PluginPanelState {
    PluginEntry* owner = nullptr;
    long long serial = 0;
    int w = 0;
    int h = 0;
    float scale = 1.0f;
    QImage image;
    bool active = false;
    bool focus = false;
    QPoint caret;
    bool childRectAsked = false;
};

/* 预览接管：插件异步交付时只带 requestId；宿主在 PreviewTake 时把 requestId
   绑到窗口，交付晚于窗口切换/选中变化时按“当前世代”丢弃（与参照 SDK 同口径）。 */
struct PreviewSession {
    XjsWindowToken token = 0;
    int fileId = -1;
};

} // namespace xjs
