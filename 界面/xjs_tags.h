#pragma once
/*
 * xjs_tags.h — 搜索框托管标签链（胶囊）与 @ 候选的界面模型
 *
 * 现有版对应 `核心/xjs_hosted.cpp` 的界面侧子集 + `界面/xjs_chrome.cpp` 的
 * `XjsHostedLayout/XjsHostedRender`。本文件只管：
 *   1) 一颗胶囊的数据（档号 + 值）、整条链的顺序；
 *   2) 胶囊条的布局（高 20、gap 4、左内边距 8、条带最多吃输入区 75%）；
 *   3) 胶囊的绘制、命中与就地编辑（编辑时输入框搬进胶囊值区）；
 *   4) 把链 + 尾词翻译成引擎多重搜索 JSON（支持的档见 BuildStages）。
 *
 * 【纪律】一窗一份，挂在 XjsSearchWindow 上；不做第二份窗口状态。
 */
#include <QJsonArray>
#include <QPainter>
#include <QRectF>
#include <QString>
#include <QVector>

#include "xjs_layout.h"
#include "xjs_skin.h"

namespace xjs {

struct Skin;   /* xjs_skin.h 已给完整定义；这里再声明一次防包含顺序把名字挡掉 */
struct Layout;

/* 档号与现有版 XjsQueryDim 同序（只落地界面支持得到的档） */
enum TagDim {
    TD_NONE = 0, TD_AI = 1, TD_NAME = 2, TD_CONTENT = 3, TD_CTIME = 4, TD_MTIME = 5,
    TD_ATIME = 6, TD_SIZE = 7, TD_TYPE = 8, TD_ATTR = 9, TD_SCORE = 10, TD_SORT = 11,
    TD_PATH = 12, TD_EXT = 13, TD_SQL = 14, TD_CONTAIN = 15, TD_STAT = 16,
    TD_GROUP = 17, TD_DEPTH = 18, TD_DOCCOUNT = 19,
    TD_CMODE = 20,  /* 搜索模式胶囊：value=模式名，modeSources/modeActive=同名多来源（live 解析模板） */
    TD_PLUGIN = 21, /* 插件清单「托管标签」胶囊：pluginId/tagId 寻址，值翻译走 OnTagRequest */
    TD_CHART = 22   /* 自绘页指令胶囊：value=脚本名；不参与查询，由宿主同步整块图表视图 (list.paint 插件读) */
};

/* 匹配目标（参照 XjsDimTarget；只对文件名/路径两档开放）：
   比到哪段文本，写进多重搜索阶段的 "匹配目标" 键。AUTO = 不写该键，由引擎自判。 */
enum TagTarget {
    TT_AUTO = 0, TT_PATH = 1, TT_FULLNAME = 2, TT_STEM = 3, TT_EXT = 4
};

/* 模式胶囊的一条来源（参照统一模式来源：用户自定义模式 + 插件模板模式）。
   TD_CMODE 同名合并时按来源顺序累积在这里，active 只指向其中一条。 */
struct TagModeSource {
    bool    plugin = false;
    QString customId;            /* plugin=false：自定义模式 id（含运行时 p: 前缀由插件视图覆盖） */
    QString pluginId;            /* plugin=true：归属插件 id */
    QString modeId;              /* plugin=true：清单模式标识 / 运行时模式完整 id */
    bool operator==(const TagModeSource& o) const {
        return plugin == o.plugin && customId == o.customId &&
               pluginId == o.pluginId && modeId == o.modeId;
    }
    bool operator!=(const TagModeSource& o) const { return !(*this == o); }
};

struct TagModeSourceInfo {
    bool    ok = false;
    QString name;
    QString type;
    QString desc;
    QString tpl;
};

struct InputTag {
    int     dim = TD_NONE;
    QString value;
    bool    generated = false;   /* @一句话 拆出来的条件（用户没直接点它） */
    bool    bad = false;         /* 值读不懂 / 这一档还没接入 → 值段红字 */
    bool    fieldOff = false;    /* 这一档依赖的索引字段没开（参照 XjsHostedTagBad：同样红字） */
    int     match = -1;          /* 文件名/内容/路径：-1 跟随窗口模式，0 通配，1 正则 */
    int     target = -1;         /* 匹配目标：-1 = 没钉（按档默认），0..4 = TagTarget */
    int     sort = -1;           /* 统计档：-1 不排 / 0 多的在前 / 1 少的在前（参照 dimSort） */
    QVector<TagModeSource> modeSources; /* TD_CMODE：同名合并的全部来源（live 解析模板） */
    int     modeActive = 0;      /* TD_CMODE：当前生效来源下标 */
    QString pluginId;            /* TD_PLUGIN：归属插件 id */
    QString tagId;               /* TD_PLUGIN：清单「托管标签」标识（回调寻址） */
    QString label;               /* TD_PLUGIN：上屏前缀（清单 标签 文字） */
    QString display;             /* 仅上屏：覆盖值段（如 SQL 档的 top-N 人话显示） */
    QString displayLabel;        /* 仅上屏：覆盖前缀（空 = 按档位默认） */
    /* 插件托管标签清单声明（历史输入 / 缓存数据 / 是否有可选输入）；建胶囊时写入。 */
    bool    historyDecl = true;
    bool    cacheDecl = true;
    bool    hasPresets = false;
    bool    callable = true;     /* 插件导出了 OnTagRequest；false = 值无法翻成查询 */
    /* 插件取值解析结果（SyncTagFields 每轮刷新）QueryJson 只读这里，避免二次回问。 */
    QString resolvedValue;
    QString resolvedType;
    QString resolvedQuery;
    /* URL ms= 的字面量段：不属任何维度，按 litMode 独立成阶段；value 只负责上屏
       （可放与执行词不同的显示名），litWord 才是真正下引擎的执行词。 */
    bool    literal = false;
    int     litMode = -1;
    QString litWord;
};

/* 档位声明：输入别名 → 档号、显示文案键、是否吃空格、@ 菜单一句话例子 */
struct TagDef {
    int     dim;
    const char* const* aliases;
    const char* labelKey;
    const char* hint;        /* @ 菜单右侧淡色提示 */
    bool    spaceInValue;
    bool    supported;       /* 当前能翻译成查询（否则建颗但值段红字） */
};

const TagDef* TagDefs();
int TagDefCount();
const TagDef* TagDefOf(int dim);
const TagDef* TagDefByAlias(const QString& alias);   /* 大小写不敏感；不认识 = nullptr */
/* 统一模式来源解析：用户自定义模式查表，插件模板模式按 pluginId/modeId 现取清单；
   来源被删/插件禁用后 ok=false。 */
TagModeSourceInfo TagResolveModeSource(const TagModeSource& src);
/* 来源能否用于某窗口：解析成功，且用户模式作用范围覆盖该窗口。 */
bool TagModeSourceApplies(const TagModeSource& src, const QString& winName);
/* 这一档依赖的索引字段名（如“文件属性”）；不依赖可选字段 = 空串。
   参照 XjsDimAvailable：字段没开时这颗条件算不出来，值段要红（fieldOff）。 */
QString TagFieldName(int dim, const QString& value);
/* 这一档的「人话例子」（参照 XjsDimPlainHint）：空串 = 该档只认字面量/枚举词，不给提示。
   判据只此一处（`搜索框.人话.*` 语言键），值区空占位统一从这里取，不许在界面里另写 if 表。 */
QString TagPlainHint(int dim);
/* 值本身能不能编成查询（分组词读不懂 = 红字；参照 XjsHostedTagBad 的 bad 一侧）。 */
bool TagValueBad(int dim, const QString& value);
/* 路径档取值：参照 XjsPathTrimTail，把带空格的串缩到最长存在的目录前缀，余下词回 tail。
   返回 true = tail 非空（发生了切分）；整串存在/带模式记号/无存在前缀 = value 为原值。 */
bool TagSplitPathTail(const QString& raw, QString* value, QString* tail);
/* 这一档的值吃不吃空格（插件档 / 未知档恒吃，与内置维度表 spaceInValue 同源）。 */
bool TagSpaceInValue(int dim);
/* 这颗胶囊能否就地编辑 / 展开值区（字面量、自定义模式、无档胶囊只看不编）。 */
bool TagCanEdit(const InputTag& t);
/* 就地编辑回写框内的形：不吃空格且值含空格时包引号（避免点开再收回被切成「胶囊+尾词」）。 */
QString TagQuoteEditValue(int dim, const QString& value);
/* 从 [from, stop) 取一颗胶囊的值（切段/就地编辑共用的唯一扫描口径）：
   吃空格的档整段都是值；不吃空格的档取一个词或引号词，剥掉外层引号；
   路径档整段不存在时按最长存在目录前缀切。*end = 吃到的截止位置。 */
QString TagTakeInlineValue(int dim, const QString& text, int from, int stop, int* end);

/* ∨ 可选输入（值直接替换这颗胶囊的值；匹配方式另走 TagAcceptsMatch）
   section = 候选浮层的分组标题（空 = 归到默认「可选输入」一段，插件候选也走空）
   hint    = 行右侧淡色说明（参照 @ 候选的 hint；空 = 不画） */
struct TagOption {
    QString value;
    QString label;
    QString section;
    QString hint;
};
QVector<TagOption> TagPresets(int dim);
bool TagAcceptsMatch(int dim);      /* 文件名/文件内容/路径可钉通配或正则 */
bool TagAcceptsTarget(int dim);     /* 文件名/路径可换"比哪段文本" */
int  TagTargetDefault(int dim, int match);   /* 没钉目标时的引擎口径（路径钉了模式 = 比路径） */
int  TagTargetEffective(const InputTag& t);  /* 实际生效目标（-1 钉了就用它，否则按档默认） */
QString TagTargetWord(int target);           /* 人话形数据串：路径/完整文件名/主文件名/扩展名 */
QString TagTargetLabelKey(int target);       /* 界面译文键：搜索框.匹配目标.* */

struct TagHistEntry;

/* 胶囊「这一档」的持久开关（参照 XjsDimFlag*：声明 = 上限、用户覆盖只存改过的项、
   On = 声明 ∧ 没被关）。直方图口径：
     · TAG_DIM_HISTORY（允许搜索记录）—— 除自定义模式胶囊外都声明；
     · TAG_DIM_AUTOOPEN（默认展开待选项）—— 这一档展得出预设清单才声明；
     · TAG_DIM_CACHE（允许缓存数据）—— 插件托管标签按清单「缓存数据」声明。 */
enum TagDimFlag { TAG_DIM_HISTORY = 0, TAG_DIM_AUTOOPEN = 1, TAG_DIM_CACHE = 2 };
bool TagDimFlagDeclared(int dim, int flag);
bool TagDimFlagOn(int dim, int flag);
void TagDimFlagSet(int dim, int flag, bool on);   /* 改完立即落盘 */
/* 带胶囊身份的开关/历史/缓存入口：内置档走 dim*，插件托管标签按 pluginId + tagId 分桶。 */
bool TagFlagDeclared(const InputTag& t, int flag);
bool TagFlagOn(const InputTag& t, int flag);
void TagFlagSet(const InputTag& t, int flag, bool on);
/* 插件托管标签取值：先问插件，答不上来按「允许缓存数据」用记下的类型/查询兜底。
   只认 wildcard/regex/sql（空类型按通配符），别的类型 = 无效取值。 */
bool TagPluginResolve(const InputTag& t, QString* type, QString* query);

/* 清掉人话生成的显示覆盖（display/displayLabel）：值/档/匹配方式一旦被用户改过，
   原句子的友好文案就不再成立（否则胶囊仍显示旧句子，实际查询已经变了）。 */
inline void TagClearDisplayOverride(InputTag& t) {
    t.display.clear();
    t.displayLabel.clear();
}

/* 值输入历史记账（参照 XjsTagHistRemember）：同值去重提到最前、每档 20 条、立即落盘；
   这一档关了「允许搜索记录」就不记（已记的留在文件里，只是不列）。
   **所有记账路径都走这一条**（编辑收口 / 候选点选 / 预设点选），不许各处自己 prepend。 */
void TagHistoryRemember(int dim, const QString& value, int match);
/* 这颗此刻生效的匹配方式（参照 XjsHostedDimMatchOf）：钉过的通配/正则原样，跟随窗口按本窗模式折算；
   不可换匹配方式的档返回 -1（历史记账存 -1，与参照 XjsTagHistRemember 同口径）。 */
int TagEffectiveMatch(const InputTag& t, int windowMode);
QVector<TagHistEntry> TagHistoryOf(const InputTag& t);
void TagHistoryRemember(const InputTag& t, const QString& value, int match);
/* 用户改了这颗的匹配方式 = 历史里同值那条跟着改档（值不换、序不动；参照 XjsTagHistSetMatch） */
void TagHistorySetMatch(const InputTag& t, const QString& value, int match);
void TagHistoryForget(const InputTag& t, const QString& value);
void TagHistoryClear(const InputTag& t);

/* 一颗链 */
class TagStrip {
public:
    QVector<InputTag> items;
    int hostMode = 0;         /* 所在窗口当前关键词模式（0 通配 / 1 正则）：历史记账取生效匹配方式用 */
    int editIndex = -1;       /* 正在就地编辑的那颗（-1 = 无） */
    int hoverIndex = -1;
    bool hoverClose = false;
    int hoverPart = -1;       /* 悬停子目标：0 卡体 / 2 ∨ / 3 ×（与 PartAt 同号，-1 = 无） */
    bool scrollHover = false; /* 鼠标在胶囊条底部横向滚动条上 */
    int selAnchor = -1;       /* 胶囊块选：锚点颗（Shift+←/拖选） */
    int selCaret = -1;        /* 胶囊块选：活动端（区间 [lo, hi)） */
    int caretIndex = -1;      /* 标签光标模式：光标条停在 items[caretIndex] 左缘（-1 = 未激活） */
    QString stash;            /* 编辑期的尾区文字 */
    QString editOriginal;     /* 打开编辑时的值（Esc = 还原） */
    QString editDisplay;      /* 打开编辑时的显示覆盖（取消/改回原值 = 还原） */
    QString editDisplayLabel;
    QString aiError;          /* 一句话没读懂时的原文（空 = 没有错误） */
    int     aiKind = 0;       /* 一句话错误种类：XJS_AIERR_*（0 没读懂 / 1 字段未开 / …） */
    bool aiToastPending = false;   /* 刚收口的一句话没读懂：下一次搜索前弹一次提示 */
    QString aiGenText;        /* 上一次已生成条件的句子；同句不重建，保住用户后加的条件 */
    bool aiGenOk = true;      /* aiGenText 那次拆句是否成立（缓存命中时同步红字状态） */

    bool Empty() const { return items.isEmpty() && editIndex < 0; }
    void Clear();
    bool HasBlockSel() const;
    int  SelLo() const;
    int  SelHi() const;
    void SelReset();
    void SelApply(int anchor, int caret);
    void RemoveRange(int lo, int hi);   /* [lo, hi) */
    bool    InCaretMode() const { return caretIndex >= 0 && caretIndex < items.size(); }
    /* 胶囊控制件/悬停态标记的显示判据：悬停、正在编辑或“标签光标”停在这颗
       （参照 XjsHostedCtlShown；布局测宽/绘制/命中三处共用，含匹配标记同口径） */
    bool    CtlShown(int i) const {
        return i >= 0 && i < items.size() &&
               (i == hoverIndex || i == editIndex || (InCaretMode() && i == caretIndex));
    }
    void EnterCaret(int index);
    void ExitCaret() { caretIndex = -1; }
    QRectF CaretRect() const { return m_caretRect; }

    /* 布局：把 L.editRect 右移；编辑期把它搬进那颗胶囊的值区。
       editText = 当前输入框文字（编辑期 = 那颗的值）。 */
    void Arrange(Layout& L, const QString& editText);

    /* 绘制胶囊底/前缀/值/×（编辑中的那颗只画前缀与值底，值由输入框画）。 */
    void Render(QPainter& p, const Layout& L, const Skin& s, const QString& editText,
                bool chainSel = false, bool caretOn = false) const;

    /* 命中：返回颗号；closeHit 回该颗的 × 是否命中。 */
    int HitTest(const QPointF& pt, bool* closeHit) const;
    /* 子目标：0 卡体 / 2 ∨ / 3 ×（未命中回 -1）。绘制、命中同源。 */
    int PartAt(const QPointF& pt) const;
    QVector<QRectF> Rects() const { return m_rects; }
    QRectF MenuRect(int i) const { return m_menuRects.value(i); }
    QRectF CloseRect(int i) const { return m_closeRects.value(i); }
    QRectF Region() const { return m_region; }
    QRectF EditValueRect() const { return m_editValueRect; }
    QRectF TailRect() const { return m_tailRect; }

    /* 胶囊条溢出时底部 4px 横向滚动条：绘制/命中/拖动同一份几何。
       链装得下 = 全部隐藏；拖动或滚轮后暂时不再自动追锚点，
       新增胶囊/打开编辑会自动回到“正在看的那颗”。 */
    bool   ScrollVisible() const { return m_scrollMax > 0.5 && m_viewW > 0; }
    bool   ScrollHoverAt(const QPointF& pt) const;
    bool   ScrollPress(const QPointF& pt);
    void   ScrollDragTo(const QPointF& pt);
    void   ScrollRelease();
    void   ScrollBy(qreal dx);
    bool   ScrollDragging() const { return m_scrollDrag; }

    /* 输入文字末尾正好是 `@别名:` → 建一颗空胶囊并展开；text 被消费掉这一段。 */
    bool TakeTrailingOpen(QString& text);
    /* 提交文字里所有 `@别名:值` 段（回车/失焦时调用）；返回是否建了颗。
       自定义模式的 `@模式名` 由宿主在搜索入口整串命中（参照 XjsHostedTrySearch），不在这里切。
       expandAi=false 只落一颗 @一句话 胶囊、不拆条件（拖放 payload 认单颗时用）。 */
    bool CommitInline(QString& text, bool expandAi = true);

    void OpenEdit(int index, const QString& tailText);
    /* 收口：写回值；cancel = 还原；一句话档顺手拆条件。返回 true = 链变了。 */
    bool CloseEdit(const QString& editedText, bool cancel = false);
    /* 就地编辑步进：与切段共用 TagTakeInlineValue；不吃空格的档（含路径）词后文字退回链尾，
       返回 true = 尾词非空并退出编辑（outTail = 并入后的尾区文字）；否则只实时同步值/bad。 */
    bool StepValueEdit(const QString& editedText, QString* outTail);
    bool StepPathEdit(const QString& editedText, QString* outTail) { return StepValueEdit(editedText, outTail); }

    void Add(int dim, const QString& value, bool generated = false);
    /* 模式名 → 胶囊（参照 XjsHostedWordAsTag）：按名收集全部同名来源（用户模式 + 插件模板模式，
       跳过 lua-exec/接管型），同名胶囊刷新来源集合并尽量保留当前来源；返回 false = 无可用普通来源。 */
    bool AddModeByName(const QString& name, const QString& winName);
    /* 作用域/来源失效修剪（参照 XjsHostedPrune）：逐颗剔除失效来源，空来源胶囊保留（报来源失效）；
       返回 true = 有来源被剔除。 */
    bool PruneModeSources(const QString& winName);
    /* 插件托管标签：dim=TD_PLUGIN，pluginId/tagId 由清单投影给出；值翻译在 QueryJson 里回问插件 */
    void AddPluginTag(const QString& pluginId, const QString& tagId, const QString& label,
                      const QString& value, bool callable, bool generated = false,
                      bool historyDecl = true, bool cacheDecl = true, bool hasPresets = false);
    void Remove(int index);

    /* 显示形（前缀 + 值，与胶囊/右键菜单标题同源；参照 XjsHostedTagText）。
       withMark = 前缀里带 [通配]/[正则]/目标/排序 标记（悬停/菜单头部口径）。 */
    QString TagText(const InputTag& t, bool withMark) const;
    /* 人话形（历史/导航栈）：`@别名:值` 用空格连起来 + 尾词。 */
    QString ChainText(const QString& tail) const;
    /* 只取 [lo, hi) 这几颗的人话形（拖出胶囊：块选中的几颗一起走）。 */
    QString ChainTextRange(int lo, int hi) const;
    /* 整串只认一颗胶囊（拖入文本 / 拖出前把文本认回胶囊）；吃剩/多颗/空值都不认。 */
    static bool ParseSingleText(const QString& raw, InputTag* out);

    /* 链 + 尾词 → 引擎多重搜索 JSON；返回空串 = 没有可执行阶段。 */
    QString QueryJson(int windowMode, const QString& tail, bool contentMode, QString* error) const;

private:
    void LayoutOne(int i, const QString& editText, qreal x, qreal y);
    qreal NaturalWidth(int i, const QString& editText) const;
    QString DisplayText(const InputTag& t) const;
    QString LabelText(const InputTag& t, bool withMark) const;
    bool  Editing() const { return editIndex >= 0 && editIndex < items.size(); }

    QVector<QRectF> m_rects;
    QVector<QRectF> m_closeRects;
    QVector<QRectF> m_menuRects;
    QRectF m_region;
    QRectF m_editValueRect;
    QRectF m_caretRect;
    QRectF m_tailRect;
    qreal  m_contentW = 0;      /* 胶囊链自然总宽 */
    qreal  m_viewW = 0;         /* 条带视口宽（= 可显示的那段） */
    qreal  m_scrollMax = 0;
    qreal  m_scroll = 0;        /* 当前横向偏移（px） */
    bool   m_scrollAuto = true; /* true = 按编辑/链尾锚点自动跟随 */
    bool   m_scrollDrag = false;
    qreal  m_scrollGrabX = 0;
    QRectF m_scrollTrack;
    QRectF m_scrollThumb;
};

/* 一句话档的本地拆句：把一句人话变成若干条件胶囊（追加到 at 后面）。
   返回 false = 一句都没认出来（调用方把这句话那颗标红）。 */
bool ExpandSentenceTag(TagStrip& strip, int at);

} // namespace xjs
