#pragma once
/*
 * xjs_skin.h — 皮肤变量（`:root` 色板，全量）
 *
 * 【事实源】skin/skin-*.css 的 `:root { --name: value; }`。禁止在代码里写死颜色。
 * 【口径】只解析色板；组件自定义区（`.search-box {}` 等）现有版宿主同样不消费，这里也不消费。
 * 【不做】热应用（那是 M8）；皮肤清单统一由 EnumerateSkinNames() 枚举。
 */
#include <QColor>
#include <QString>
#include <QStringList>

namespace xjs {

struct Skin {
    /* 表面 / 边框 */
    QColor bg1;            /* --bg1 窗口渐变起点 */
    QColor bg2;            /* --bg2 渐变终点 */
    QColor panel;          /* --panel 面板/标题栏/输入框底 */
    QColor panel2;         /* --panel-2 次级面板 */
    QColor border;         /* --border 分隔线 */
    QColor borderStrong;   /* --border-strong 强调描边 */
    /* 文字 */
    QColor text;           /* --text */
    QColor textDim;        /* --text-dim */
    QColor textFaint;      /* --text-faint */
    QColor snippet;        /* --snippet 内容片段正文 */
    /* 强调 / 状态 */
    QColor accent;         /* --accent */
    QColor accent2;        /* --accent2 */
    QColor accentSoft;     /* --accent-soft */
    QColor ok;             /* --ok */
    QColor okSoft;         /* --ok-soft */
    QColor err;            /* --err */
    QColor errSoft;        /* --err-soft */
    QColor warn;           /* --warn */
    /* 列表 / 浮层 / 图表 */
    QColor rowHover;       /* --row-hover */
    QColor hl;             /* --hl 匹配词 */
    QColor hlBg;           /* --hl-bg */
    QColor timeBadge;      /* --time-badge */
    QColor menuBg;         /* --menu-bg 浮层玻璃底 */
    QColor driveTrack;     /* --drive-track 容量条轨道 */
    QColor zebraBg;        /* --zebra-bg 交错行底 */
};

/* 读一个皮肤文件；失败返回 false 并给原因。不做任何兜底色。 */
bool LoadSkin(const QString& path, Skin* out, QString* err);

/* 按"可执行同级 → 构建树相对路径"的顺序找 skin-<name>.css；找不到返回空串。 */
QString FindSkinFile(const QString& name);

/* 可用皮肤名清单（skin-*.css，按文件名排序；找不到返回空）。
   设置页网格、插件 skins.list、MCP /catalog 共用这一份枚举。 */
QStringList EnumerateSkinNames();

} // namespace xjs
