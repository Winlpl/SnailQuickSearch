#pragma once
/*
 * xjs_dims.h — 全部 DIP 常量的唯一出口
 *
 * 【纪律】任何 .cpp 里出现尺寸数字 = 违规；一律从这里取。
 * 【出处】逐条标在常量后：
 *         · chrome    = 现有版 `界面/xjs_chrome.cpp::XjsChromeLayout`
 *         · list      = 现有版 `界面/xjs_list.cpp` 列几何 / 行渲染
 *         · status    = 现有版 `界面/xjs_statusbar.cpp`
 *         · app.h     = 现有版 `核心/xjs_app.h`（行高表 / 图标表 / 按钮枚举）
 *         · cross     = `工程口径/跨平台.md` 第 11 节（最小尺寸、缩放热区）
 * 【注意】新增常量必须写清出处；没出处的常量不许进本文件。
 */
namespace xjs::dims {

/* ---------- 窗口（cross） ---------- */
inline constexpr int kMinWidth      = 380;
inline constexpr int kMinHeight     = 260;
inline constexpr int kResizeEdge    = 6;
inline constexpr int kMainWidth     = 1216;   /* 现有版实测客户区 */
inline constexpr int kMainHeight    = 836;

/* ---------- 窗口外观（macOS 风格，2026-12-07） ---------- */
inline constexpr int kInactiveDimAlpha = 56;   /* 失焦暗化叠层不透明度（0..255，约 22%，对齐 macOS 失焦观感） */
inline constexpr int kMacWindowCorner  = 10;   /* macOS 无边框窗圆角（pt；Big Sur+ 系统窗口 ≈10） */

/* ---------- 标题栏（chrome） ---------- */
inline constexpr int kTitlebar      = 40;
inline constexpr int kTitleIconSize = 18;     /* 绘制侧固定 18，布局侧不预算 */
inline constexpr int kTitleIconLeft = 12;

/* ☰ 菜单按钮：x 48 / y 6..34；宽 = 24 + 实测"菜单"文本 + 10，省文字档 34 */
inline constexpr int kMenuLeft      = 48;
inline constexpr int kMenuTop       = 6;
inline constexpr int kMenuBottom    = 34;
inline constexpr int kMenuIconW     = 34;
inline constexpr int kMenuPadLeft   = 24;
inline constexpr int kMenuPadRight  = 10;
inline constexpr int kMenuGapToSearch = 16;

/* ---------- 搜索框（chrome） ---------- */
inline constexpr int kSearchTop     = 5;
inline constexpr int kSearchBottom  = 35;
inline constexpr int kSearchRadius  = 8;
inline constexpr int kSearchMinW    = 200;
inline constexpr int kSearchRightGap = 12;    /* 搜索框右界 → 筛选框/按钮组 */
inline constexpr int kSearchDragThreshold = 6; /* 未聚焦按住搜索框：越 6px = 拖窗（现有版 s_searchDragPending 同值） */
inline constexpr int kModeBtnInsetL = 3;
inline constexpr int kModeBtnInsetR = 31;
inline constexpr int kModeBtnTop   = 7;
inline constexpr int kModeBtnBottom = 33;
inline constexpr int kHistoryInsetR = 3;
inline constexpr int kHistoryInsetL = 29;
inline constexpr int kClearW        = 28;
inline constexpr int kEditInset      = 2;      /* 输入区上下各内缩 2 */
inline constexpr int kSearchGlowRadius = 12;   /* 皮肤 .search-box 辉光（仅 nvidia 这类覆盖用） */

/* ---------- 筛选下拉（chrome） ---------- */
inline constexpr int kFilterTop      = 5;
inline constexpr int kFilterBottom   = 35;
inline constexpr int kFilterPadW     = 58;     /* 图标 12 起画 + 名称 + 箭头位 */
inline constexpr int kFilterIconW    = 46;     /* 省文字档 */
inline constexpr int kFilterGapToBtn = 12;
inline constexpr int kFilterGapToSearch = 12;

/* ---------- 筛选分类栏（标题栏下方档；2026-12-01 新增） ---------- */
inline constexpr int kFilterBarH       = 44;   /* 有横向滚动条时的整条分类栏高；无条时按 ChipTop×2 + ChipH 收为 38 */
inline constexpr int kFilterBarPadX    = 12;
inline constexpr int kFilterBarChipTop = 6;
inline constexpr int kFilterBarChipH   = 26;
inline constexpr int kFilterBarChipPadX = 12;
inline constexpr int kFilterBarChipGap = 6;
inline constexpr int kFilterChipArrowW = 16;   /* 分类按钮右侧下拉箭头的独立命中/占位宽 */
inline constexpr int kFilterScrollH    = 8;    /* 分类栏底部横向滚动条轨道高 */
inline constexpr int kFilterScrollGapBottom = 2;

/* ---------- 窗口按钮（chrome / app.h） ---------- */
inline constexpr int kWinBtnW        = 32;
inline constexpr int kWinBtnH        = 28;
inline constexpr int kWinBtnMarginR  = 8;
inline constexpr int kWinBtnGap      = 2;
inline constexpr int kOverflowW      = 40;
inline constexpr int kWinBtnRadius   = 6;
/* Mac 风格红黄绿：12px 圆，左起 16px，间距 8px（对齐 macOS 标题栏视觉） */
inline constexpr int kMacLightD      = 12;
inline constexpr int kMacLightGap    = 8;
inline constexpr int kMacLightLeft   = 16;

/* ---------- 列表（chrome / list / app.h） ---------- */
inline constexpr int kListHeadH      = 28;
inline constexpr int kListPad        = 12;     /* 列区左右 padding（列宽算法里的 pad） */
inline constexpr int kCellPadX       = 8;      /* 列内文字左右内缩 */
inline constexpr int kHeadSortReserve = 14;    /* 排序箭头预留宽 */
inline constexpr int kRowGap         = 2;      /* 行可视高 = 行高 - 2（行槽保留 2px 缝） */
inline constexpr int kRowRadius      = 9;      /* 行底圆角（严密档 5） */
inline constexpr int kRowRadiusDense = 5;
inline constexpr int kRowBarInset    = 7;      /* 选中条上下内缩（严密档 4） */
inline constexpr int kRowBarInsetDense = 4;
inline constexpr int kRowBarW        = 3;
inline constexpr float kRowBarRadius = 1.5f;
inline constexpr int kIconGapList    = 8;      /* 列表档：图标右缘 → 名称文字 */
inline constexpr int kIconGapDetails = 11;
inline constexpr int kScrollBandW    = 11;     /* 纵向滚动条带宽 */
inline constexpr int kScrollThumbW   = 8;
inline constexpr int kScrollThumbInsetR = 3;
inline constexpr int kScrollBandGapTop = 2;
inline constexpr int kScrollBandGapBottom = 6;
inline constexpr int kScrollPadNoPreview = 10; /* 列区右侧让位（无预览 / 有预览） */
inline constexpr int kScrollPadPreview = 7;
inline constexpr int kScrollThumbMin  = 24;    /* 纵/横 thumb 最小长（现有版 XjsV/HThumbGeom 同值） */
inline constexpr int kScrollHTrackH  = 8;      /* 横向滚动条轨道高 */
inline constexpr int kScrollHTrackGapBottom = 3; /* 轨道底距列表底 */
inline constexpr int kScrollHTrackPadNoPreview = 5; /* 无预览时轨道右缘内缩 */
inline constexpr int kScrollHitTol    = 2;     /* 横向轨道上下命中容差 */

/* 行高与图标档（app.h 原表，索引 = 视图档 VM_*） */
inline constexpr int kRowH[5]   = {28, 34, 54, 116, 142};
inline constexpr int kSnippetBandH = 22;   /* 内容搜索：行底命中片段带（现有版 XjsSnippetBandH） */
inline constexpr int kIconPx[5] = {16, 16, 32, 48, 72};
inline constexpr int kGridItemW[5] = {0, 0, 0, 100, 140};   /* app.h XJS_GRID_ITEM_W */
inline constexpr int kViewList  = 1;           /* 默认档（配置缺省 "list"） */

/* ---------- 状态栏（chrome / status） ---------- */
inline constexpr int kStatusbarH    = 36;
inline constexpr int kStatusTextLeft = 20;
inline constexpr int kStatusTextRightReserve = 320;
inline constexpr int kStatusBtnTop  = 5;
inline constexpr int kStatusBtnH    = 26;

/* ---------- 空态（list::XjsRenderEmptyState） ---------- */
inline constexpr int kEmptyCenterRatioPct = 38;   /* cy = top + (bottom-top)*0.38 */
inline constexpr int kEmptyGlowR     = 80;
inline constexpr int kEmptyArtW      = 48;
inline constexpr int kEmptyArtH      = 40;
inline constexpr int kEmptyArtRound  = 4;
inline constexpr float kEmptyArtStroke = 1.2f;
inline constexpr int kEmptyTipTop    = 52;
inline constexpr int kEmptyTipH      = 24;
inline constexpr int kEmptySubTop    = 78;
inline constexpr int kEmptySubH      = 20;
inline constexpr int kEmptyHintTop   = 100;
inline constexpr int kEmptyHintH     = 20;
inline constexpr int kEmptyTextHalfW = 200;
inline constexpr int kEmptySubHalfW  = 240;

/* ---------- 自绘菜单（旧版菜单口径：行高/分隔/内边距/缩进/让位） ---------- */
inline constexpr int kMenuRowH        = 28;
inline constexpr int kMenuSepH        = 9;
inline constexpr int kMenuPad         = 5;
inline constexpr int kMenuIndentIcon  = 36;
inline constexpr int kMenuIndentCheck = 26;
inline constexpr int kMenuTailPlain   = 10;
inline constexpr int kMenuTailArrow   = 22;
inline constexpr int kMenuSubMaxW     = 190;   /* sub 列让位上限（DIP） */
inline constexpr int kMenuRowRadius   = 6;
inline constexpr int kMenuPanelRadius = 8;
inline constexpr int kMenuSubMinW     = 140;
inline constexpr int kMenuSubMaxPanelW = 320;
inline constexpr int kMenuIconX       = 18;    /* 图标中心距面板左缘 */
inline constexpr int kMenuCheckX      = 14;
inline constexpr int kMenuCheckTail   = 16;    /* 有图标行勾选标记改放右侧时占的尾槽宽 */

/* ---------- 预览面板（预览面板口径） ---------- */
inline constexpr int kPreviewMinW     = 280;   /* XJS_PREVIEW_MIN_W */
inline constexpr int kListMinW        = 320;   /* XJS_LIST_MIN_W：预览加宽的唯一约束 */
inline constexpr int kSidebarMinW     = 140;   /* 侧栏宽度下限（布局与拖动同源） */
inline constexpr int kSidebarMaxW     = 360;   /* 侧栏宽度上限（布局与拖动同源） */
inline constexpr int kSidebarResizerHitPad = 3; /* 侧栏右缘分隔条左右额外命中带 */
inline constexpr int kPreviewDefW     = 400;   /* 默认/窄档宽 */
inline constexpr int kPreviewHeadH    = 40;
inline constexpr int kPreviewResizerW = 3;
/* 分隔条两侧的额外命中带：视觉线 3px，命中向左右各外扩 3px。
   参照实现只认 3px 视觉线本身，用户反馈“左侧拖不动”，故命中带独立于画线加宽。 */
inline constexpr int kPreviewResizerHitPad = 3;
inline constexpr int kPreviewTextLineH = 17;
inline constexpr int kPreviewIconBig  = 64;
inline constexpr int kPreviewIconHead = 22;

/* ---------- 字号（d2d 文本格式表，px） ---------- */
inline constexpr int kFontMenu      = 12;
inline constexpr int kFontHead      = 12;
inline constexpr float kFontRow     = 12.5f;
inline constexpr int kFontDim       = 12;      /* 别名/评分列（d2d 字表 g_tfDim） */
inline constexpr int kFontTiny      = 11;
inline constexpr int kFontStatus    = 12;
inline constexpr int kFontTip       = 14;
inline constexpr int kFontChip      = 12;
inline constexpr int kFontBig       = 22;      /* 预览大字（驱动器百分比；g_tfBig） */
inline constexpr int kFontCardVal   = 13;      /* 预览卡片值（g_tfCardVal） */
inline constexpr int kFontTitle     = 12;

} // namespace xjs::dims
