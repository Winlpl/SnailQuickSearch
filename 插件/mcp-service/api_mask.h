/*
 * api_mask.h — 截图 / GIF 录像的**隐私打码**接缝
 * ============================================================================
 * 为什么要有这一层: 截图与录像会把用户自己的东西一起带出去 —— 列表里的文件名、
 * 「文件夹」列里的上级目录 (等于把整个盘的目录结构摊开)、还有搜索框里的词。
 * 外部 AI/脚本拿到一张"证据截图"就能读到这些, 而用户往往只想着"让它看看界面长什么样"。
 *
 * 做法: 让宿主报出**它此刻正在用的界面几何** (window.layout, 与渲染同源), 本模块按
 * 「名称/文件夹/…」挑出列矩形, 在这块像素上做马赛克。**绝不在插件里猜行高与列位置** ——
 * 猜偏一点就是"以为打了码、其实漏在外面", 比不打码更坏。
 *
 * 三个消费者共用一份实现:
 *   ① take_screenshot 与任意端点的 shot=1/shot=file (PNG)
 *   ② record_gif_start (逐帧, 录制线程自己按快照矩形打, 不编组 UI 线程)
 * 打码只动像素, 不动数据: 工具回执里的 路径/名称 字段照旧是真的 (那是调用方自己要的
 * 检索结果), 这里只管"给外人看的图"。
 */
#ifndef XJS_MCP_API_MASK_H
#define XJS_MCP_API_MASK_H

#include <cstdint>
#include <string>
#include <vector>

#include "xjs_plugin_sdk.h"

struct Args;   /* 定义在 api_common.h */

/* 打码规格 —— 由参数 打码 / mask 解析而来:
     缺省 / false            = 不打码 (保持旧行为, 调用方不主动要就不遮)
     true                    = 「常用」档 = 名称列 + 文件夹列 + 搜索框 + 侧栏目录树
                               (文件名/上级目录/关键词/盘的目录结构, 这四处是最容易漏的)
     字符串或数组            = 指定项。**列名不设白名单**: AI 自己给中文列名即可 (列是用户在
                               界面上配置/改名/增删的, 插件里不该有封闭清单); 与宿主报的
                               字段(稳定键)/标题(界面显示) 做宽松匹配 (相等 → 同义词 → 包含),
                               所以「名称」「文件名」「目录名称」指同一列, 「大小」也命中「文件大小」。
                               面板: 搜索框 / 侧栏 / 预览 / 状态栏
                               "全部"/"all"/"*" = 所有可见列 + 四个面板
                               "全部列" = 只遮所有可见列
                               "整窗" = 客户区整块遮死 (最保险, 画面不可读)
   对不上的名字不会静默: 全都不对上 = 假 + err (附当前可见列清单); 部分对上 = 照遮 + 回执点名。 */
struct MaskSpec {
    bool any = false;
    bool allColumns = false;
    bool searchBox = false;     /* 搜索框 (框里输入的关键词) */
    bool side = false;          /* 左侧目录树/盘符 —— 目录结构本身就是路径隐私 */
    bool preview = false;
    bool statusbar = false;
    bool wholeClient = false;   /* 整窗遮死: 不做任何"挑列"的推断, 全画面马赛克 */
    std::vector<std::string> items;   /* 调用方给的列名原文 (UTF-8); 是否命中在 MaskBuild 里判定 */
};

bool MaskParse(const Args& a, MaskSpec* spec, std::string* err);

/* 一个要遮的矩形 (窗口坐标 · 物理像素, 与抓帧位图逐像素对齐) */
struct MaskRect {
    float l = 0, t = 0, r = 0, b = 0;
    std::string label;    /* 回执用: "名称"/"文件夹"/"搜索框"/"侧栏目录树"… */
};

/* 布局快照 + 挑出来的矩形。winW/winH = 取几何那一刻的窗口像素尺寸 (缩放映射的基准) */
struct MaskLayout {
    bool ok = false;
    int winW = 0, winH = 0;
    /* 取几何那一刻该窗的屏幕矩形 (多窗时用来确认"这几何属于我要录的那一扇") */
    int scrL = 0, scrT = 0, scrR = 0, scrB = 0;
    std::vector<MaskRect> rects;
    /* 列表行区整块 (网格视图 / "录制中窗口尺寸变了" 的兜底): 宁可整块遮掉画面难看,
       也不让文件名顺着遮罩边缘漏出去 */
    bool hasArea = false;
    MaskRect area;
    std::string note;     /* 用户可读的一句话: 遮了哪些、为什么什么都没遮 */
};

/* 取一次界面几何的原始 JSON (window.layout 回包) —— get_window_layout 工具与 MaskBuild 共用,
   保证"看列名"和"打码"取的是同一份东西。只能从 HTTP 工作线程调 (内部编组 UI 线程)。 */
bool MaskLayoutRawJson(XjsWindowToken windowToken, std::string* out, std::string* err);

/* 取几何 + 按 spec 挑矩形 (仅搜索窗有列表; 设置窗/商城窗 = ok 但 rects 空 + note 说明)。
   hostApiMissing = 宿主太旧没有 window.layout → 假 + err (打码做不到就明说, 不静默放行)。
   内部经 UiPost 编组到 UI 线程 —— **只能在 HTTP 工作线程调用**, 录制线程不要调它
   (录制线程拿 start 时算好的快照用, 见 api_gif.cpp)。 */
bool MaskBuild(const MaskSpec& spec, XjsWindowToken windowToken, int targetKind,
               MaskLayout* out, std::string* err);

/* 就地打码: px = w×h 的图像, bpp 3 = RGB / 4 = BGRA; 矩形按 winW/winH → w/h 等比映射。
   马赛克 (块内取平均色), 块边长随输出宽自适应 —— 保留"有几行、哪块有内容"的结构,
   但字一个都认不出来。 */
void MaskApplyPixels(uint8_t* px, int w, int h, int bpp, const MaskLayout& lay);

/* PNG 字节 → 解码 → 打码 → 重新编码。失败 = 假 (调用方要么报错, 要么明确告知没打码;
   绝不悄悄回一张没遮的原图)。 */
bool MaskPngBytes(std::string* png, const MaskLayout& lay, std::string* err);

/* 回执里的一句话 (如 "打码: 名称、文件夹") */
std::string MaskDescribe(const MaskSpec& spec, const MaskLayout& lay);

#endif /* XJS_MCP_API_MASK_H */
