#include "xjs_nl_crt.h"
/* xjs_nl_ai_sizegate.cpp — @一句话拆句器的大小/评分·元数据维度闸·整数列两档认领（自 xjs_nl_ai.cpp 拆分，契约见 xjs_nl.h） */
#include "xjs_nl_ai_int.h"

/* ==================== 大小 / 评分 ==================== */
std::wstring XjsAiStripTailDe(std::wstring v) {
    while (!v.empty() && v.back() == L'的') { v.pop_back(); v = XjsNlTrim(v); }
    return v;
}
/* size 档的"纯类型词"返回值 (`文件夹` → IsDir=1) 不是尺寸条件 —— 只有带 Size 谓词的才算。
   少了这道闸, 尾段大小会把 `视频或文件夹` 里的"文件夹"当成大小条件截走 (2026-10-19 回归) */
bool XjsAiSizeHasPred(const std::string& sql) { return sql.find("Size") != std::string::npos; }
/* 切点 i 是不是把"数量 + 尺寸单位"从中间劈开了 (`超过500|兆` / `小于10|K` / `1.5|G`).
   头/尾两段切分档 (SizeHead / SizeTail / BareCountTail) 都靠它挡住这一刀:
   劈开之后量级字被甩到后半截, 尺寸档只看到 `超过500` = 500 **字节**, 而 `兆` 会掉进名称字面量
   (`超过500兆的视频` 曾静默出 Size > 500 AND 名字含"兆" 的假条件, 2026-11-04 复查实锤)。
   左邻 = 数字/中文数字/小数尾/几/半/余 —— `几十兆` `1.5G` `五百兆` 都在这一类;
   右邻 = 尺寸单位 (中文量级字, 或 K/M/G/T/P/B 单字母且后面不再接字母, 免得劈开英文单词)。 */
bool XjsAiSizeUnitSplit(const std::wstring& s, size_t i) {
    if (i == 0 || i >= s.size()) return false;
    const wchar_t l = s[i - 1];
    const bool leftNum = (l >= L'0' && l <= L'9') || XjsNlIsCnNum(l) ||
                         l == L'几' || l == L'多' || l == L'余';
    if (!leftNum) return false;
    if (l == L'.') return false;                       /* 小数点是数字内部, 单位还没到 */
    static const wchar_t* const U[] = {
        L"字节", L"比特", L"兆", L"千", L"万", L"亿", L"吉", L"太", L"拍", L"艾", L"百", L"十", NULL };
    for (const wchar_t* const* p = U; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() >= i + n && s.compare(i, n, *p) == 0) return true;
    }
    const wchar_t r = s[i];
    if (r == L'k' || r == L'K' || r == L'm' || r == L'M' || r == L'g' || r == L'G' ||
        r == L't' || r == L'T' || r == L'p' || r == L'P' || r == L'b' || r == L'B')
        return i + 1 >= s.size() || !iswalpha(s[i + 1]);
    return false;
}
/* ==================== 分辨率 / 时长 / 周期的形状 (引擎没有这些维) ==================== */
/* 尺寸单位表里裸 `P` = PB、`K` = KB (手册写了, `1P`/`1K` 有断言在案), 但**句子里**
   `1080p的视频` 的默认读法是分辨率 —— 1080PB 的文件不存在, 读成尺寸就是静默错
   (2026-10-22 实测: `Size >= '1105920TB'`)。分岔口径 (照手册既有"修饰词与单位不抢档"):
     ① 裸写法挂在影像/图片类格式词前面 (`1080p的视频` `2K影片` `1920x1080的电影`) = 画质修饰词,
        与 4K/8K/超清/无损同族 → 无操作剥掉, 只留格式条件;
     ② 明写了维度标签 (`分辨率是4k的` `时长超过1小时`) = 这一维查不了 → 红字 (XjsAiExplainFailure)。
   `单个数字 + K` 才进分辨率 (`1K`/`500K` 是真体积), 且必须紧跟影像名词。 */
static bool XjsAiResTokenShape(const std::wstring& w0) {
    std::wstring w = XjsNlTrim(w0);
    while (!w.empty() && w.back() == L'的') w.pop_back();
    if (w.empty()) return false;
    size_t i = 0;
    while (i < w.size() && w[i] >= L'0' && w[i] <= L'9') i++;
    if (i == 0) return false;
    const wchar_t c = i < w.size() ? w[i] : 0;
    if (i + 1 == w.size() && (c == L'p' || c == L'P')) return i >= 3;      /* 1080p 720p 480p */
    if (i + 1 == w.size() && (c == L'k' || c == L'K')) return i == 1;      /* 2K 4K 8K */
    if (i >= 3 && (c == L'x' || c == L'X' || c == L'×')) {                 /* 1920x1080 (含被截半的 1920x) */
        if (i + 1 == w.size()) return true;
        size_t k = i + 1, d2 = 0;
        while (k < w.size() && w[k] >= L'0' && w[k] <= L'9') { k++; d2++; }
        return k == w.size() && d2 >= 2;
    }
    return false;
}
/* 影像/图片类格式词 —— 分辨率写法只有挂在这几个词前面才读成画质 */
static bool XjsAiIsVideoNoun(const std::wstring& t) {
    static const wchar_t* const W[] = {
        L"视频", L"影片", L"电影", L"片子", L"短片", L"小视频", L"短视频", L"动漫", L"动画", L"番剧",
        L"剧集", L"连续剧", L"电视剧", L"纪录片", L"预告片", L"宣传片", L"微电影", L"直播回放",
        L"回放", L"录像", L"录屏", L"影像", L"视频文件", L"影片文件",
        L"图片", L"图像", L"照片", L"相片", L"截图", L"图", L"照片文件", L"图片文件", NULL };
    for (const wchar_t* const* p = W; *p; p++) if (t == *p) return true;
    return false;
}
/* 画质词形状: `2K` / `4K` / `8K` / `16K` —— 与手册里已定的 4K/8K/超清/无损 同一族,
   挂在影像名词前面当无操作修饰词读。K 值清单与 XjsAiResTokInText / 入口 META 表同一张:
   只有 2/4/8/16, `10K/32K/64K` 是真体积 —— 旧判据收任意 1~2 位数字, 与 2026-11-05
   收窄后的同族判据对同一个 `10K` 给出两种答案 (2026-11-06 对账补齐) */
static bool XjsAiQualityTokenShape(const std::wstring& w) {
    std::wstring t = XjsNlTrim(w);
    while (!t.empty() && t.back() == L'的') t.pop_back();
    size_t i = 0;
    while (i < t.size() && t[i] >= L'0' && t[i] <= L'9') i++;
    if (i + 1 != t.size() || i < 1 || i > 2) return false;
    if (t[i] != L'k' && t[i] != L'K') return false;
    if (i == 1) return t[0] == L'2' || t[0] == L'4' || t[0] == L'8';
    return t[0] == L'1' && t[1] == L'6';
}
/* `1080p的` + `视频` / `2K` + `影片`: 前缀那一截是画质修饰, 不是尺寸 */
bool XjsAiResModPrefix(const std::wstring& pre, const std::wstring& noun) {
    return XjsAiQualityTokenShape(pre) && XjsAiIsVideoNoun(noun);
}
/* `64位的程序` / `32位系统`: 位数不是尺寸 (`64位` 按 bit 折成 8 字节是胡说)。
   只认**整串就是** `<数字>位` 或 `<数字>位的<格式/类型词>` 这两种形状 */
bool XjsAiBitTokenShape(const std::wstring& w) {
    std::wstring t = XjsNlTrim(w);
    size_t i = 0;
    while (i < t.size() && t[i] >= L'0' && t[i] <= L'9') i++;
    return i >= 1 && i + 1 == t.size() && t[i] == L'位';
}
static bool XjsAiIsFormatNoun(const std::wstring& t) {
    return !t.empty() && !XjsNlExtSql("Ext", t).empty();
}
/* 一整句是不是"分辨率/位数 + (可选`的`) + 格式词"或"分辨率/位数 + `的`" (`1080p的视频` / `64位的程序`
   / `1920x1080电影` / 递归里的 `1080p的`)。`2K`/`4K` 这一族只在后面站着**影像名词**时才当画质
   (手册里 4K/8K = 无操作修饰词; `500K的文件` 这类多位数仍是真体积) */
bool XjsAiResModClause(const std::wstring& s) {
    std::wstring t = XjsNlTrim(s);
    for (size_t len = 1; len <= t.size(); len++) {
        const std::wstring tok = t.substr(0, len);
        bool restOk = false;
        std::wstring rest = XjsNlTrim(t.substr(len));
        if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
        if (XjsAiQualityTokenShape(tok)) {
            /* `2K`/`4K` 这一族: 只有后面站着**影像名词**才当画质 (手册口径; `2K的文件` 仍是 2KB) */
            restOk = XjsAiIsVideoNoun(rest);
        } else if (XjsAiResTokenShape(tok) || XjsAiBitTokenShape(tok)) {
            /* p 形 / NxN / 位数: 后面空的、只剩`的`、或是格式/类型词, 都不该读成尺寸 */
            restOk = rest.empty() || XjsAiIsFormatNoun(rest);
        }
        if (restOk) return true;
    }
    return false;
}
/* 两段里"一段是分辨率写法、另一段是影像名词" (`视频` + `1080p` / `1080p` + `电影`) */
bool XjsAiResModPair(const std::wstring& a, const std::wstring& b) {
    return (XjsAiResTokenShape(a) && XjsAiIsVideoNoun(XjsAiStripTailDe(b))) ||
           (XjsAiResTokenShape(b) && XjsAiIsVideoNoun(XjsAiStripTailDe(a)));
}
/* 时长 (`30秒的视频` / `2小时的电影`): 引擎没有"时长"这一列。这些数量单位挂在格式词前面时
   既可能是时长也可能是时间窗, 靠"有没有方向词"分不开就是猜 —— 一律不当时间读, 让它红字。
   写了方向词的仍是时间窗 (`半小时以内的视频` `最近30秒`), 与相对量口径一致 */
/* 时长单位 (报错时说"没有时长这一列"也共用这一张表)。表序 = 同位置长词优先 */
extern const wchar_t* const XJS_AI_DURATION_UNITS[] = {
    L"秒钟", L"秒", L"分钟", L"刻", L"小时", L"钟头", NULL
};
bool XjsAiDurationShape(const std::wstring& s0) {
    const std::wstring s = XjsNlTrim(s0);
    if (s.empty()) return false;
    size_t i = 0;
    while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]) || s[i] == L'.' || s[i] == L'点' ||
                            s[i] == L'几' || s[i] == L'半' || s[i] == L'多' || s[i] == L'十' ||
                            s[i] == L'百' || s[i] == L'千' ||
                            /* `个` 只作数字与单位之间的量词 (`一个半小时` = 时长, 不是"1.5 小时前
                               修改" 的时间窗, 2026-10-23 真实语料实锤); `一个月` 不受影响 ——
                               单位表刻意不收 月/年, 走不进时长判据 */
                            (s[i] == L'个' && i > 0 && (XjsNlIsCnNum(s[i - 1]) || iswdigit(s[i - 1]))))) i++;
    if (i == 0 || i >= s.size()) return false;
    /* 单位**按前缀**认最长的那一个 (`45分钟…` / `一分钟不到…` 都算, 只看"整串等于单位"会漏) */
    size_t ul = 0;
    for (const wchar_t* const* p = XJS_AI_DURATION_UNITS; *p; p++) {
        const size_t n = wcslen(*p);
        if (n > ul && s.size() >= i + n && _wcsnicmp(s.c_str() + i, *p, n) == 0) ul = n;
    }
    if (!ul) return false;
    const std::wstring body = s.substr(i + ul);
    if (body.empty()) return false;                       /* 裸 `半小时` = 相对量 (时间窗), 不是时长 */
    /* 单位后面先是"上界/约数"那一族 = 时长 (`45分钟以上的` / `一分钟不到的`)。
       这道判据排在方向词闸**之前** —— `不到` 里含着 `到`, 先否决就把这一族读回时间窗了 */
    static const wchar_t* const TAILW[] = { L"以上", L"以下", L"不到", L"不足", L"超过", L"出头",
        L"左右", L"上下", NULL };
    for (const wchar_t* const* p = TAILW; *p; p++) {
        const size_t n = wcslen(*p);
        if (body.size() >= n && _wcsnicmp(body.c_str(), *p, n) == 0) return true;
    }
    static const wchar_t* const DIR[] = { L"内", L"以内", L"之内", L"以前", L"之前", L"之后", L"以后",
        L"前", L"后", L"以来", L"往回", L"往前", L"最近", L"近", L"过去", L"这", L"那", L"来", L"到",
        L"至", L"间", NULL };
    /* 写了方向词的是时间窗 (`半小时以内的视频` / `2小时以后`), 与相对量口径一致 */
    for (const wchar_t* const* p = DIR; *p; p++)
        if (s.find(*p) != std::wstring::npos) return false;
    std::wstring rest = XjsNlTrim(body);
    if (!rest.empty() && rest[0] == L'的') rest = XjsNlTrim(rest.substr(1));
    while (!rest.empty() && rest.back() == L'的') { rest.pop_back(); rest = XjsNlTrim(rest); }
    /* 单位后面什么都不剩 (`30秒的`)，或剩下的就是个格式/类型词 (`30秒的视频` / `2小时的电影`) = 时长。
       `1小时录的视频` 那种中间还夹动词的不在这里, 交给时间动词链路 */
    if (rest.empty()) return true;
    return XjsAiIsFormatNoun(rest);
}
/* ============ 引擎根本没有的"元数据维度"闸 (2026-10-30 十万句语料 P0) ============
   码率/帧率/页数/水印/哈希/作者/批注… 这些是**文件的元数据**（EXIF/文档属性/音视频参数），
   引擎索引里没有这些列。在此之前的口径是"只靠失败后的 XjsNlAiNoDimName 报维度名"——
   但 `带对焦模式的照片` 这类句子会**解析成功**（落成 NAME[对焦模式]+EXT[照片] 这种
   "名字含这几个字"的假条件，静默换义），失败判据永远轮不到。语料实测 d10 元数据行
   误拆率 13.8%（706/5100）。这道闸在**链路入口**拦：句中出现元数据维度词且不是
   "名称/正文标签 + 关系词"的取值上下文 → 整句回假，由 NoDimName 报维度名。
   保护（不拦）的三种情况：
   ① 取值上下文 —— 维度词紧前面是 名称/正文标签 + （方位）+ 关系词（`文件名带水印`
      = 名字里搜"水印"、`文件内容含密码` = 正文搜"密码"，都是有断言锁着的合法读法）；
   ② 时间动词同形 —— `批注` 两边都是动词（`上个月批注过的合同` 是时间查询）；
   ③ 后面直接跟着 过/了/着（动词用法 `批注着`）。
   词表来源 = 语料生成器 gen\d10.py 的 META 维度束 + r24 报错口径对齐的 横向/竖屏。 */
static const wchar_t* const XJS_AI_META_DIMS[] = {
    /* 不收的词（被矩阵锁绿的合法读法占用）：
       `版本号`/`超链接` = 文件名特征表的词根（`文件名只有版本号`/`文件名开头是超链接`）；
       `iso`/`MD5` = 已知扩展名（`大小超过1G的iso`）；
       裸 `GPS` = r19 锁绿的名称字面量（`五一拍的带GPS的照片`）—— 只收 `GPS定位`；
       `EXIF信息` 保留（r24 的"值当字面量"读法让位给语料口径：那是拍摄参数查询） */
    L"打印分辨率", L"分辨率", L"码率", L"帧率", L"时长", L"采样率", L"声道数", L"色深",
    L"位深", L"焦距", L"感光度", L"页数", L"字数", L"行数", L"打开次数",
    L"打印次数", L"EXIF信息", L"EXIF", L"exif", L"GPS定位", L"拍摄地点",
    L"相机型号", L"光圈", L"快门速度", L"快门次数", L"旋转方向", L"拍摄朝向", L"透明通道",
    L"透明背景", L"HDR标记", L"hdr", L"字幕轨", L"音轨", L"音频流", L"内嵌字幕", L"外挂字幕",
    L"硬字幕", L"章节标记", L"封面图", L"封面分辨率", L"歌词文件", L"歌词偏移", L"位图模式",
    L"色彩空间", L"景深信息", L"作者", L"标题", L"题目", L"书名", L"主题", L"备注", L"标签",
    L"关键词", L"版权信息", L"ISBN", L"isbn", L"页眉", L"页脚", L"批注", L"修订记录",
    L"段落数", L"图片数", L"表格数", L"链接目标", L"字体嵌入", L"水印", L"密码",
    L"打开密码", L"数字签名", L"哈希值", L"哈希", L"校验和", L"拥有者",
    /* `版本号`/`超链接`/`MD5` 回收进闸表 (2026-10-30 第四轮): 它们同时是名称特征词/已知
       扩展名不假, 但**无标签上下文**的 `版本号超过3.0的文档`/`带MD5呢` 会乱拆成
       SIZE[.0]+NAME[...] 假条件 —— 名称特征读法由"名称标签直连"保护兜住
       (`文件名只有版本号`/`文件名开头是超链接` 照绿), `iso` 仍不收 (纯格式词无此纠缠) */
    L"版本号", L"超链接", L"MD5", L"md5",
    L"访问权限", L"同步状态", L"云占位状态", L"最近打开时间", L"创建者", L"最后修改人",
    L"语言标记", L"重复内容", L"重复", L"去重", L"重名", L"相似度", L"编码格式", L"镜头型号",
    L"创建软件", L"压缩方法", L"加密算法", L"音量增益", L"淡入淡出", L"循环标记", L"全景模式",
    L"连拍序列", L"滤镜名称", L"图层层数", L"矢量标记", L"裁剪标记", L"旋转角度", L"色温",
    L"白平衡", L"曝光补偿", L"闪光灯", L"测光模式", L"对焦模式", L"防抖标记", L"麦克风型号",
    L"响度标准化", L"播放增益", L"专辑序号", L"光盘序号", L"流派标记", L"发行年份", L"总标题",
    L"分块大小", L"恢复记录", L"注释字段", L"横向", L"竖屏",
    /* 排序/筛选说法里点到的不存在列 (2026-10-30 十万句语料 d04/d08/d09): 引擎没有这些列,
       红字要报**维度名**而不是"没读懂" */
    L"观看次数", L"清晰度", L"压缩率", L"笔画", L"长度", L"长短", L"缩略图",
    L"最里层", L"最外层", L"最深处",
    /* 页码/脚注/尾注 (2026-11-11 探针锁红: `页码从1开始的文件` / `带脚注的论文` 曾落成
       NAME 字面量假条件; NoDimName 表里早有这三截, 只是句子解析成功轮不到它)。
       劈词判据挡住长名词里的半截词 (`页码器` / 商品详情页脚…) */
    L"页码", L"脚注", L"尾注",
    /* 歌手/专辑/编码族补齐 (2026-10-31 百万句语料 池B 误判收口): 裸 `编码` (`hevc编码的视频`
       曾落 NAME[hevc编码] 恒空假条件)、`歌手/主唱/演唱/专辑/唱片/画质`, 与分辨率**值形**
       (`有没有8K的影片` 曾静默丢掉 8K 只剩 EXT[影片]) —— 池B 这些维度引擎没有, 红字才对 */
    L"歌手", L"主唱", L"演唱", L"专辑", L"唱片", L"编码", L"画质",
    L"4k", L"2k", L"8k", L"16k", L"1080p", L"720p", L"480p", L"2160p",
    L"4K", L"2K", L"8K", L"16K", L"1080P", L"720P", L"480P", L"2160P",
    /* `透明的图片` = 问透明通道那一维 (引擎没有) —— 长词 `透明通道/透明背景` 排在前面先命中,
       这里是它们之外的口语裸形 (2026-11-04 复查: 曾静默落成 NAME[透明] 假条件) */
    L"透明", NULL
};
/* 句中有没有"未被保护"的元数据维度词。真 = 命中，*word 回那个词（NoDim 报维度名用）。
   只在**已经打算让整句失败**的调用点用（链路入口闸 / NoDimName），成立的写法轮不到这里。 */
/* 元数据维度词的**劈词判据** (2026-11-07 十亿行行业级普查: `XjsAiMetaDimHit` 与
 * `XjsNlAiNoDimName` 两张表共用这一份，两边口径不许漂)。词表命中 ≠ 用户在问那一维:
 * `找主题海报提案` 的 `主题`、`商品详情页数据导出` 的 `页数`、`商品详情页脚本` 的 `页脚`、
 * `老赵发我的权限系统日志` 的 `权限` 都是**长名词被劈开**留下的半个词，谎报"索引里没有 X
 * 这一列"会把用户引去改措辞。
 * 真 = 这一处不算在问那一维 (交回链路按字面量/其它档读):
 *   · 词后面紧跟着一个汉字且不是谓语/方位/虚词 (`主题`+`海报`) —— 长在同一个名词里
 *   · 词前面是一条**时间短语** (`双十一期间批注的客户违约案例`) —— 那位置是动词, 与 ② 同族
 * 假 (照旧拦): 词后是数字/取值 (`帧率60的视频`)、是 的/里/多少/超过/为空 (`透明的图片`、
 * `书名里有三国的pdf`、`有没有页数`)、就是句尾, 或词前挂着 带/有/含/设置/输入/根据 (`带权限的文件`)。
 * 表内以 ASCII 开头的条目 (4K/1080P/MD5/exif/gps…) 不走这一判据 —— 它们的"独立站着"
 * 口径在各自的 ASCII 让位闸里写死。 */
bool XjsAiDimWordGlued(const std::wstring& s, size_t at, size_t n) {
    if (s.empty() || at + n > s.size()) return false;
    const wchar_t c0 = s[at];
    if (c0 < 0x80) return false;                          /* ASCII 词形另判 (ASCII 让位闸) */
    static const wchar_t* const LCTX[] = {
        L"带", L"有", L"含", L"无", L"没", L"缺少", L"缺乏", L"需要", L"要求", L"设置",
        L"修改", L"输入", L"忘记", L"去掉", L"清除", L"保护", L"加密", L"显示", L"隐藏",
        L"查看", L"看", L"查", L"按", L"照", L"依", L"根据", L"不带", L"不含", L"没有",
        L"是否有", L"有没有", L"多少", NULL };
    static const wchar_t* const RBRK[] = {   /* 词后面挂这些字 = 谓语/虚词/方位/连接词, 不是长在同一个词里 */
        L"的", L"地", L"了", L"是", L"为", L"不", L"没", L"无", L"多", L"大", L"小",
        L"高", L"低", L"长", L"相", L"对", L"齐", L"空", L"缺", L"里", L"中", L"内",
        L"上", L"下", L"前", L"后", L"有", L"带", L"含", L"超", L"等", L"和", L"与",
        L"或", L"及", L"最", L"更", L"很", L"也", L"都", L"还", L"又", L"就", L"却",
        L"但", L"要", L"可", L"能", L"会", L"请", L"让", L"别", L"之", L"而", L"且",
        L"排", L"序", L"按", L"来", L"去", L"到", L"从", L"往", L"，", L"。", L"、",
        L"；", L"：", L"?", L"？", L"!", L"！", NULL };
    /* 少数词**不参与劈词豁免**: 它们不会长成别的词的一部分, 而 `重复横杠的文件` 这类
       名称特征说法被豁免后就成了 NAME[重复横杠] 恒空假条件 (矩阵锁红) */
    static const wchar_t* const ALWAYS_DIM[] = { L"重复", L"去重", L"相似度", L"重名",
                                                 L"随机", L"打乱", L"乱序", L"打开次数", NULL };
    /* 例外: `连续重复` / `反复重复` 前贴着循环词 = 名称特征 ("名字里有连续重复的字符"),
       不是"找重复文件"那一维 —— 整句照旧走名称档的反向引用正则 (2026-12-03 语料:
       入口闸拦住后补救梯子把 `文件名连续` 读成 NAME[连续]、`重复` 落 NoDim 红字) */
    static const wchar_t* const LOOP_WORD[] = { L"连续", L"反复", L"循环", L"不断", NULL };
    for (const wchar_t* const* q = ALWAYS_DIM; *q; q++)
        if (n == wcslen(*q) && _wcsnicmp(s.c_str() + at, *q, n) == 0) {
            for (const wchar_t* const* lw = LOOP_WORD; *lw; lw++) {
                const size_t ln = wcslen(*lw);
                if (at >= ln && _wcsnicmp(s.c_str() + at - ln, *lw, ln) == 0) return true;
            }
            return false;
        }
    /* 这一截其实是**正文检索触发语**的一部分 (`表格里带有关键词马斯克的`):
       说法整条覆盖本词 = 用户在搜正文, 不是在问"关键词"那一列 */
    static const wchar_t* const BODYTRIG[] = {
        L"带有关键词", L"含有关键词", L"包含关键词", L"有关键词", L"关键词是", L"关键词为", NULL };
    for (const wchar_t* const* q = BODYTRIG; *q; q++) {
        const size_t cn = wcslen(*q);
        if (cn <= n || at + n < cn) continue;
        if (_wcsnicmp(s.c_str() + at + n - cn, *q, cn) == 0) return true;
    }
    const std::wstring lft = s.substr(0, at);
    const std::wstring rgt = s.substr(at + n);
    for (const wchar_t* const* q = LCTX; *q; q++) {
        const size_t cn = wcslen(*q);
        if (lft.size() >= cn && _wcsicmp(lft.c_str() + lft.size() - cn, *q) == 0) return false;
    }
    bool rightGlued = !rgt.empty() && rgt[0] >= 0x80;
    if (rightGlued)
        for (const wchar_t* const* q = RBRK; *q; q++) {
            const size_t cn = wcslen(*q);
            if (rgt.size() >= cn && _wcsnicmp(rgt.c_str(), *q, cn) == 0) { rightGlued = false; break; }
        }
    if (rightGlued) return true;
    if (rgt.empty()) return false;                        /* 词挂在句尾 = 在问那一维 */
    XjsNlAiCond tc;                                       /* 动词位置 (前面整截是一条时间短语) */
    std::wstring preT = lft;
    while (!preT.empty() && (preT.back() == L'的' || preT.back() == L'地')) preT.pop_back();
    preT = XjsAiNormHead(XjsNlTrim(preT));
    return !preT.empty() && XjsAiTryTime(preT, &tc);
}
bool XjsAiMetaDimHit(const std::wstring& s, std::wstring* word) {
    /* 分辨率值形 宽x高 (1920x1080 / 3840x2160): 两侧 ≥3 位数字才算 (4x4 这类名字不拦) */
    for (size_t i = 3; i + 4 < s.size(); i++) {
        if (s[i] != L'x' && s[i] != L'X' && s[i] != L'×') continue;
        size_t a = i, b = i + 1, na = 0, nb = 0;
        while (a > 0 && iswdigit(s[a - 1])) { a--; na++; }
        while (b < s.size() && iswdigit(s[b])) { b++; nb++; }
        if (na >= 3 && nb >= 3) {
            if (word) *word = L"分辨率";
            return true;
        }
    }
    /* 裸 `带GPS的照片` = 整句主体就是"问拍摄地点那一维": 剥掉尾上的影像名词/的 后只剩
       [带|有]?GPS 整词才拦 (落 NAME[带GPS] 是恒空假条件, 2026-11-11 探针锁红)。
       前面挂着别的条件 (`五一拍的带GPS的照片`) 照旧让名称档按字面量读 ——
       r19 锁绿口径不动 (见 XJS_AI_META_DIMS 表头注释)。 */
    {
        std::wstring core = XjsNlTrim(s);
        for (bool cut = true; cut && core.size() > 3;) {
            cut = false;
            for (int l = (int)std::min<size_t>(core.size(), 6); l >= 1; l--) {
                if (XjsAiIsVideoNoun(core.substr(core.size() - (size_t)l))) {
                    core = XjsNlTrim(core.substr(0, core.size() - (size_t)l));
                    cut = true; break;
                }
            }
            if (!cut && core.size() > 1 && core.back() == L'的') {
                core.pop_back();
                while (!core.empty() && core.back() == L'的') core.pop_back();
                core = XjsNlTrim(core);
                cut = true;
            }
        }
        if (core == L"GPS" || core == L"带GPS" || core == L"有GPS") {
            if (word) *word = L"拍摄地点";
            return true;
        }
    }
    for (const wchar_t* const* p = XJS_AI_META_DIMS; *p; p++) {
        const size_t n = wcslen(*p);
        for (size_t at = s.find(*p); at != std::wstring::npos; at = s.find(*p, at + 1)) {
            /* 分辨率**值形** (4K/2K/8K/16K/1080P…) 必须独立站着: `512K` / `1024K` 的尾巴
               `2K` / `4K` 是大小单位, 不是分辨率说法。旧写法在链路入口把 `>=512K的截图`
               整句锁红, 还谎报"索引里没有 2K 这一列" (2026-11-04 亿级语料普查 4262 条
               代表行实锤: 单独喂 `>=512K的截图` 一样红)。邻居只认 ASCII 字母数字 ——
               中文词 (`大于4K` / `4K的电影`) 不算粘连, 真正的分辨率说法照旧拦。
               与 XjsNlAiNoDimName 的 ASCII 让位闸同一份口径 */
            if (iswdigit((*p)[0])) {
                const auto alnum = [](wchar_t c) {
                    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
                           (c >= L'A' && c <= L'Z');
                };
                if ((at > 0 && alnum(s[at - 1])) ||
                    (at + n < s.size() && alnum(s[at + n]))) continue;
                /* 短数字 + K (`2K` / `4K` / `8K`) 是**双读词**: 后面站着影像名词 (`2K的视频`) =
                   画质 (拦, 报"没有分辨率"); 其余场合 (`2K的文件` / `4K的压缩包`) 按体积读 ——
                   引擎有 Size 列, 用不着说"没有这一维"。与 XjsAiResModClause 的 2K/4K 口径同源
                   (2026-11-04 复查: `2K的文件` 曾被整句锁红, 断言期望一直是 2KB) */
                /* 表里 2K/4K/8K/16K 与 2k/4k/8k/16k 两形都收, 这一闸原来只比大写 `K` →
                   `2k的文件` 拿不到"后面站影像名词才算分辨率"的让位, 整句锁红还谎报
                   "索引里没有 2k 这一列", 而 `2K的文件` 照常按 2KB 绿 (2026-11-05 审计实锤) */
                const wchar_t lastCh = (*p)[n - 1];
                if ((lastCh == L'K' || lastCh == L'k') && n <= 3) {
                    std::wstring rest = s.substr(at + n);
                    while (!rest.empty() && (rest[0] == L'的' || rest[0] == L'是' || rest[0] == L'为'))
                        rest = XjsNlTrim(rest.substr(1));
                    if (!XjsAiIsVideoNoun(rest)) continue;
                }
            }
            /* `书名号` 是标点词不是"书名"那一维 (`书名号开头` 是名称特征, 2026-11-03 审计) */
            if (_wcsicmp(*p, L"书名") == 0 && at + n < s.size() && s[at + n] == L'号') continue;
            /* ② 时间动词同形 (`批注` 两边都是动词): `上个月批注过的合同` 是时间查询。
               表带 NULL 哨兵 —— range-for 必须判空 (本项目三次踩过同一坑, 见口径文档) */
            bool isVerb = false;
            for (const auto& v : XJS_AI_TIME_VERBS) {
                if (!v.w) break;
                if (_wcsicmp(v.w, *p) == 0) { isVerb = true; break; }
            }
            if (isVerb) break;
            /* ③ 后面直接是 过/了/着 = 动词用法 */
            if (at + n < s.size() && (s[at + n] == L'过' || s[at + n] == L'了' || s[at + n] == L'着'))
                continue;
            /* ④ **名词头位置** (2026-11-05 十亿语料普查: `把今天拍的缩略图调出来` 1,050 行、
               `誊写完的歌词` 275 行整族红在"词表命中即拦")。词挂在条件后面**当名词头** ——
               紧前面是 `的`、后面只剩 句尾动作补语/语气词或到串尾 —— 是在问"叫这些名字的文件",
               不是问元数据列。真问元数据的写法词后面还跟着别的字
               (`带缩略图的图片` / `缩略图数量` / `水印大小`), 字面量陷阱
               (`文件名叫重复` —— 前面不是 `的`) 照旧拦。 */
            if (at > 0 && s[at - 1] == L'的') {
                if (at + n == s.size()) continue;
                std::wstring rest = s.substr(at + n);
                static const wchar_t* const TAIL[] = {
                    L"调出来", L"翻出来", L"找出来", L"捞出来", L"挑出来", L"列出来",
                    L"拎出来", L"拽出来", L"归置出来", L"拣出来", L"拾掇出来", L"拿出来",
                    L"弄出来", L"整出来", L"显示出来", L"调出", L"给我", L"看看", L"瞧瞧",
                    L"呗", L"吧", L"哦", L"哈", L"呢", L"啦", L"嘛", L"呀", L"啊", L"哟", L"咯", NULL };
                for (bool cut = true; cut && !rest.empty();) {
                    cut = false;
                    for (const wchar_t* const* q = TAIL; *q; q++) {
                        const size_t tn = wcslen(*q);
                        if (rest.size() >= tn && rest.compare(0, tn, *q) == 0) {
                            rest = XjsNlTrim(rest.substr(tn));
                            cut = true;
                            break;
                        }
                    }
                }
                if (rest.empty()) continue;
            }
            /* ① 取值上下文: 紧前面是 名称/正文标签 (+方位) (+关系词)，或**方位型关系词**
               (`文件名带水印` = 名字里搜"水印"; `内含密码的文档` = 正文搜"密码" ——
               两条都是矩阵锁绿的合法读法)。裸 `带/有/含` 不算 (`带密码的压缩包` 说的是
               加密属性那一维，不是搜"密码"两个字) */
            {
                std::wstring pre = s.substr(0, at);
                static const wchar_t* const COP[] = {
                    L"包含", L"含有", L"包括", L"带有", L"提到", L"提到过", L"写到", L"写着",
                    L"写到过", L"出现", L"出现过", L"讲到", L"讲到过", L"讲的是", L"说到",
                    L"谈到", L"像", L"匹配", L"符合", L"满足", L"里有", L"中有", L"内有",
                    L"里头有", L"中间有", L"内含", L"里含", L"中含", L"里头带", L"内带",
                    /* 否定形关系词 (`正文不含水印` / `内容没有密码`): 词是**被搜的值**不是
                       元数据列 —— 不补的话否定正文搜索整句红而肯定形 (`内容包含密码`) 绿,
                       同一句话两种命 (2026-11-03 审计) */
                    L"不包含", L"不包括", L"不含", L"没有", L"不带",
                    L"含", L"带", L"有", NULL };
                static const wchar_t* const PART[] = { L"的", L"里", L"中", L"内", NULL };
                for (bool cut = true; cut && !pre.empty();) {
                    cut = false;
                    for (const wchar_t* const* q = PART; *q; q++) {
                        const size_t pn = wcslen(*q);
                        if (pre.size() > pn && pre.compare(pre.size() - pn, pn, *q) == 0) {
                            pre = pre.substr(0, pre.size() - pn);
                            cut = true;
                            break;
                        }
                    }
                }
                bool hadCop = false;
                bool positional = false;
                for (const wchar_t* const* q = COP; *q; q++) {
                    const size_t cn = wcslen(*q);
                    if (pre.size() >= cn && pre.compare(pre.size() - cn, cn, *q) == 0) {
                        positional = pre.size() > cn &&
                                     (pre[pre.size() - cn - 1] == L'里' || pre[pre.size() - cn - 1] == L'中' ||
                                      pre[pre.size() - cn - 1] == L'内');
                        if (!positional && (*q)[0] != L'\0' &&
                            ((*q)[0] == L'里' || (*q)[0] == L'中' || (*q)[0] == L'内'))
                            positional = true;                          /* 里有/里头有/内含 … */
                        pre = pre.substr(0, pre.size() - cn);
                        hadCop = true;
                        break;
                    }
                }
                if (hadCop) {
                    /* 方位字挂在关系词**前面** (`文件名里包含水印`): 上面那轮 PART 剥不到
                       (那时 pre 的结尾还是 `含`), COP 剥完才露出来 —— 补剥一轮, 下面的
                       标签检查才够得着。同族 `文件名里有水印` (里有 是整词)/`文件名包含水印`
                       (无方位) 都绿, 唯这一形整句红 (2026-11-06 审计) */
                    for (bool cut = true; cut && !pre.empty();) {
                        cut = false;
                        for (const wchar_t* const* q = PART; *q; q++) {
                            const size_t pn = wcslen(*q);
                            if (pre.size() > pn && pre.compare(pre.size() - pn, pn, *q) == 0) {
                                pre = pre.substr(0, pre.size() - pn);
                                cut = true;
                                break;
                            }
                        }
                    }
                    /* **名称标签** + 关系词 = 在名字里搜这几个字 (`文件名带水印`);
                       **正文标签** + 关系词 = 在正文里搜 (`文件内容含密码`, 矩阵锁绿)。
                       方位型关系词 (里/中/内+动词, 无标签) 只保 `密码` (`内含密码的文档`
                       矩阵锁绿; `文档里有水印` 是元数据查询, 放行就是误拆 —— 2026-10-30
                       第四轮语料 24 条回升实锤) */
                    static const wchar_t* const NAMELBL[] = {
                        L"文件名", L"主文件名", L"名字", L"名称", L"主名", NULL };
                    static const wchar_t* const BODYLBL[] = { L"正文", L"内容", NULL };
                    bool hadLabel = false;
                    for (const wchar_t* const* q = NAMELBL; *q; q++) {
                        const size_t ln = wcslen(*q);
                        if (pre.size() >= ln && pre.compare(pre.size() - ln, ln, *q) == 0) { hadLabel = true; break; }
                    }
                    if (!hadLabel) {
                        for (const wchar_t* const* q = BODYLBL; *q; q++) {
                            const size_t ln = wcslen(*q);
                            if (pre.size() >= ln && pre.compare(pre.size() - ln, ln, *q) == 0) { hadLabel = true; break; }
                        }
                    }
                    if (hadLabel || (positional && _wcsicmp(*p, L"密码") == 0)) continue;
                }
                /* 标签直连 (无关系词): **名称标签**才放行 —— `名字长度超过50`/`文件名只有版本号`/
                   `文件名开头是超链接` 是名称特征档自己的说法; **正文标签直连不放行**
                   (`内容重复的文档` = 查重是元数据, 不是搜"重复"二字, 2026-10-30 第四轮
                   语料 199 条实锤)。`文件的哈希值` 的 `文件` 不在标签表 → 照拦 */
                {
                    static const wchar_t* const LABEL2[] = {
                        L"文件名", L"主文件名", L"名字", L"名称", L"主名", NULL };
                    bool hadLabel2 = false;
                    for (const wchar_t* const* q = LABEL2; *q; q++) {
                        const size_t ln = wcslen(*q);
                        if (pre.size() >= ln && pre.compare(pre.size() - ln, ln, *q) == 0) { hadLabel2 = true; break; }
                    }
                    if (hadLabel2) continue;
                }
                /* 名称特征两读词 (版本号/超链接/MD5 = 文件名特征表的词根): **裸词 = 特征查询**
                   (`版本号` / `开头是版本号` 矩阵锁绿), **带比较/取值语 = 元数据查询**
                   (`版本号超过3.0的文档` / `超链接是空的文档` 照拦) —— 两读靠词后那一截区分。
                   md5 多认"相同/一样/一致"一族 (`md5相同的文件` 是在问文件哈希那一维,
                   收成 NAME[md5相同] = 恒空假条件, 2026-11-11 探针锁红); 版本号不收 ——
                   `版本号相同的文件` 由"名称特征 + 分组重复"那颗承接 (锁绿) */
                {
                    static const wchar_t* const FEAT[] = { L"版本号", L"超链接", L"MD5", L"md5", NULL };
                    bool feat = false;
                    bool isMd5 = false;
                    for (const wchar_t* const* q = FEAT; *q; q++)
                        if (_wcsicmp(*p, *q) == 0) { feat = true; isMd5 = wcsstr(*q, L"md5") || wcsstr(*q, L"MD5"); break; }
                    if (feat) {
                        static const wchar_t* const CMP[] = { L"超过", L"大于", L"低于", L"小于",
                                                              L"不低", L"不高", L"不止", L"不足",
                                                              L"是空", L"为空", L"有空", L"缺失",
                                                              L"是", L"为", NULL };
                        static const wchar_t* const CMP_MD5[] = { L"相同", L"一样", L"一致", NULL };
                        bool isQuery = false;
                        for (const wchar_t* const* q = CMP; *q; q++) {
                            const size_t cn = wcslen(*q);
                            if (at + n + cn <= s.size() &&
                                _wcsnicmp(s.c_str() + at + n, *q, cn) == 0) { isQuery = true; break; }
                        }
                        if (!isQuery && isMd5)
                            for (const wchar_t* const* q = CMP_MD5; *q; q++) {
                                const size_t cn = wcslen(*q);
                                if (at + n + cn <= s.size() &&
                                    _wcsnicmp(s.c_str() + at + n, *q, cn) == 0) { isQuery = true; break; }
                            }
                        if (!isQuery) continue;              /* 特征读法, 放行 */
                    }
                }
            }
            /* ⑤ 劈词闸 (判据与 NoDimName 共用一份, 见 XjsAiDimWordGlued 函数头) */
            if (XjsAiDimWordGlued(s, at, n)) continue;
            if (word) *word = *p;
            return true;
        }
    }
    return false;
}
/* 目录层级 (`二级目录` / `第三层子文件夹里的文件` / `第一层目录里的exe`): 引擎没有"第几层"这一列。
   `级` 同时是评分单位字 (xjs_nl_score.cpp 的 UNIT 表), 裸 `二级` 按评分读是胶囊 `@评分:二级` 的合法值 ——
   所以**必须后面真站着容器词**才算层级。实锤: `二级目录` 曾出 `Score >= 2 AND IsDir = 1` 这条
   谁也看不懂的条件 (2026-10-29 真实语料) */
bool XjsAiDepthPhrase(const std::wstring& s0) {
    static const wchar_t* const CONT[] = { L"目录", L"文件夹", L"盘", L"磁盘", L"文件夹里", NULL };
    const std::wstring s = XjsNlTrim(s0);
    size_t i = 0;
    if (i < s.size() && (s[i] == L'第' || s[i] == L'共')) i++;
    const size_t d0 = i;
    while (i < s.size() && (iswdigit(s[i]) || XjsNlIsCnNum(s[i]))) i++;
    if (i == d0) return false;                                  /* 没有数字就不是"第几层" */
    if (i >= s.size() || (s[i] != L'级' && s[i] != L'层')) return false;
    std::wstring rest = XjsNlTrim(s.substr(i + 1));
    while (!rest.empty() && (rest[0] == L'子' || rest[0] == L'次' || rest[0] == L'的'))
        rest = XjsNlTrim(rest.substr(1));                       /* `第三层子文件夹` / `两层的目录` */
    if (rest.empty()) return false;                             /* 裸 `二级` 照旧交评分档 */
    for (const wchar_t* const* p = CONT; *p; p++)
        if (rest.size() >= wcslen(*p) && _wcsnicmp(rest.c_str(), *p, wcslen(*p)) == 0) return true;
    return false;
}
/* **没有单位的裸小数** (`2.0` / `1.5` / `2.0的文件` 的数值那截): 尺寸档会把它按字节读成
   `Size >= 2`, 而小数点后面的位数在字节上没有意义 —— 用户写 `2.0` 说的是版本号/日期不是体积
   (`版本号是2.0的程序` 曾多出这样一颗, 2026-10-29 真实语料)。
   只拦小数: 裸整数 `29` 仍是既有"29 字节"读法; 带单位字的 `1.5G` / `500兆` 不受影响 */
bool XjsAiNoUnitDecimalOnly(const std::wstring& s0) {
    std::wstring s = XjsNlTrim(s0);
    size_t ts = 0;
    int isDir = 0;
    if (XjsNlTypeTail(s, &ts, &isDir) && ts > 0) {                 /* 尾上的类型词先让开再看数值 */
        std::wstring head = XjsNlTrim(s.substr(0, ts));
        while (!head.empty() && head.back() == L'的') { head.pop_back(); head = XjsNlTrim(head); }
        if (!head.empty()) s = head;
    }
    while (!s.empty() && s.back() == L'的') { s.pop_back(); s = XjsNlTrim(s); }
    if (s.find(L'.') == std::wstring::npos) return false;
    bool hasDigit = false;
    for (const wchar_t c : s) {
        if (iswdigit(c)) { hasDigit = true; continue; }
        if (c != L'.') return false;                               /* 站着单位字/别的字 = 不是纯小数 */
    }
    return hasDigit;
}
/* 周期 (`每周三` / `每月1号` / `每年3月` / `每个周末`): 用户问的是"每逢那一格", 引擎的日期谓词
   是一段**连续区间**, 给一个窗口就是偷换意思 (实锤 `每周三修改的` 曾读成昨天那一天)。
   只在这一族前面站 `每` 时拦; `每个文件夹` 那种量词不受影响 */
bool XjsAiRecurShape(const std::wstring& s0) {
    std::wstring s = XjsNlTrim(s0);
    if (s.empty() || s[0] != L'每') return false;
    s = XjsNlTrim(s.substr(1));
    static const wchar_t* const Q[] = { L"一个", L"一", L"个", NULL };
    for (const wchar_t* const* p = Q; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() > n && _wcsnicmp(s.c_str(), *p, n) == 0) { s = XjsNlTrim(s.substr(n)); break; }
    }
    static const wchar_t* const U[] = { L"星期", L"礼拜", L"周", L"月", L"年", L"季", L"日", L"天", NULL };
    for (const wchar_t* const* p = U; *p; p++) {
        const size_t n = wcslen(*p);
        if (s.size() >= n && _wcsnicmp(s.c_str(), *p, n) == 0) return true;
    }
    return false;
}

/* 串里**任何位置**站着分辨率写法 (`大于720p` / `4k以下` / `超过1920x1080`): 尺寸档整档拒收。
   上一轮只挡了"整串就是 `1080p`"那一种, 带算子的写法照旧落成 `Size >= 720PB`
   (2026-10-22 实测 `大于720p的视频`)。裸 `p`/`K` 仍是手册里的单位 (`1P`/`1K` 有断言)，
   但"三位数以上 + p"与"N×N"在文件搜索里没有第二种读法 */
bool XjsAiResTokInText(const std::wstring& w) {
    static const wchar_t* const ALLOW_TAIL[] = {
        L"以下", L"以上", L"以内", L"之内", L"左右", L"之间", L"的", NULL };
    auto tailIsBareModifier = [&](const std::wstring& r) {
        std::wstring x = XjsNlTrim(r);
        for (const wchar_t* const* p = ALLOW_TAIL; *p; p++) {
            const size_t n = wcslen(*p);
            if (x.size() < n || _wcsnicmp(x.c_str(), *p, n) != 0) continue;
            x = XjsNlTrim(x.substr(n));
            while (!x.empty() && x.back() == L'的') { x.pop_back(); x = XjsNlTrim(x); }
            if (!x.empty() && x[0] == L'的') x = XjsNlTrim(x.substr(1));
            return x.empty();
        }
        return false;
    };
    bool videoClause = false;
    static const wchar_t* const VID[] = {
        L"视频", L"影片", L"电影", L"片子", L"短片", L"动漫", L"动画", L"录像", L"录屏", L"影像",
        L"图片", L"图像", L"照片", L"相片", L"截图", NULL };
    for (const wchar_t* const* p = VID; *p; p++) if (w.find(*p) != std::wstring::npos) { videoClause = true; break; }
    for (size_t i = 0; i + 1 < w.size(); i++) {
        if (w[i] < L'0' || w[i] > L'9') continue;
        size_t j = i;
        while (j < w.size() && w[j] >= L'0' && w[j] <= L'9') j++;
        if (j >= w.size()) { i = j; continue; }
        const wchar_t c = w[j];
        if (j - i >= 3 && (c == L'p' || c == L'P')) return true;                  /* 1080p / 720p */
        if (j - i >= 3 && (c == L'x' || c == L'X' || c == L'×') && j + 1 < w.size() &&
            w[j + 1] >= L'0' && w[j + 1] <= L'9') return true;                    /* 1920x1080 */
        /* `4K` 这一族: 句子本身提到影像/图片 (`4k以下的电影`)、这一截就是被切下来的前缀
           (`4k以下的`)，或剥掉算子尾巴后什么都不剩 (`2K`) —— 都不当 2KB。
           `2K的文件` / `500K的文件` 仍是真体积 (2026-10-22 断言)。
           位数收窄 (2026-11-05 十亿语料普查 2,214 条实锤): 分辨率 K 值只有 2K/4K/8K/16K
           (与入口 META 表同一张清单) —— `10K/15K/32K/64K/100K` 全是真体积, 旧判据
           `1~2 位数字 + K` 把 `>=10K的婚礼录像` 整族锁成"没有分辨率"; 现在两位数只认
           `16K`, 其余交回尺寸档 (带算子的 `>=10K` 更是明摆着问体积)。
           一位数那一支同轮补齐 (2026-11-05 复查漏改): 旧判据收**任意**一个数字, 于是
           `1K/3K/5K/7K/9K的视频` 既不进尺寸档 (本函数拦) 又落不进"没有分辨率"的报错,
           修饰词被当无操作剥掉 = 只剩 `EXT[视频]`, 用户唯一的限定静默没了; 现在按
           META 那张清单只认 2/4/8 (+16), 其余与 `10K的视频` 同路出 SIZE + EXT */
        if (((j - i == 1 && (w[i] == L'2' || w[i] == L'4' || w[i] == L'8')) ||
             (j - i == 2 && w[i] == L'1' && w[i + 1] == L'6')) &&
            (c == L'k' || c == L'K')) {
            const std::wstring r = XjsNlTrim(w.substr(j + 1));
            if (videoClause || r.empty() || tailIsBareModifier(r)) return true;
        }
        i = j - 1;   /* 整段数字只查一次: `500k` 的子串 `00k` 不许再当 2K (2026-10-24 语料实锤) */
    }
    return false;
}
/* 两颗正选扩展名的后缀清单不相交 (`文档的视频`: 文档集 ∩ 视频集 = ∅) = AND 起来恒空。
   排除式 (`不要视频` / `没有文档`) 与纯类型词 (`文件` / `文件夹` = 只出 IsDir 不出清单) 不参与判定 */
static bool XjsAiExtSetOf(const std::wstring& v, std::vector<std::wstring>* set) {
    const std::string sql = XjsNlExtSql("Ext", v);
    /* 排除式两种形都要挡: 两个及以上才编 `NOT IN`, **单个排除值是 `Ext != 'txt'`** ——
       只查 NOT IN 时 `排除pdf的视频` 的 {pdf} 被当正选集去和 {mp4…} 求交, 判成"永远搜不到"
       (2026-11-05 审计实锤; 同族其余三处判据都同时挡 `!=` 与 `NOT IN`) */
    if (sql.empty() || sql.find("NOT IN") != std::string::npos || sql.find("!=") != std::string::npos)
        return false;
    for (size_t p = 0; (p = sql.find('\'', p)) != std::string::npos;) {
        const size_t e = sql.find('\'', p + 1);
        if (e == std::string::npos) break;
        std::string one = sql.substr(p + 1, e - p - 1);
        for (auto& ch : one) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);   /* 大小写混着写的后缀集 */
        std::wstring w;
        for (unsigned char ch : one) w += (wchar_t)ch;                            /* 后缀集恒 ASCII */
        set->push_back(w);
        p = e + 1;
    }
    return !set->empty();
}
bool XjsAiExtImpossiblePair(const std::wstring& a, const std::wstring& b) {
    std::vector<std::wstring> sa, sb;
    if (!XjsAiExtSetOf(a, &sa) || !XjsAiExtSetOf(b, &sb)) return false;
    for (const auto& x : sa) for (const auto& y : sb) if (x == y) return false;
    return true;
}

bool XjsAiTrySizeScore(const std::wstring& s, XjsNlAiCond* out) {
    /* 段首挂着 `的` = 上一颗条件的连排尾巴 (`三四个M的小文件` 切出 `的小文件` /
    `五一拍的超过1G` 切出 `的超过1G`), 不是独立条件 —— 收了就是第二颗 SIZE
    (与前者 AND 可能恒空, 值里还带着 `的`)。让它落回上层按尾段归并 (2026-10-24 语料) */
    if (!s.empty() && s[0] == L'的') return false;
    /* 分辨率写法 (`1080p的视频` / 带算子的 `大于720p`) 与时长 (`30秒的视频`): 不是尺寸。
       引擎没有时长/分辨率列, 也不许当时间窗/尺寸读 */
    if (XjsAiResModClause(s) || XjsAiDurationShape(s) || XjsAiResTokInText(s)) return false;
    if (XjsAiNoUnitDecimalOnly(s)) return false;      /* 无单位的裸小数不是尺寸 (`版本号是2.0的程序`) */
    /* 修饰语尾巴 (`大于100M的视频` 剥掉扩展名后剩 `大于100M的`): 原句先试, 不行再试剥尾 `的`。
       值必须存**真的解析通过的那一版** —— 存原句会让宿主再解析一次时又读不懂 */
    std::vector<std::wstring> cands;
    cands.push_back(s);
    std::wstring t = s;
    while (!t.empty() && t.back() == L'的') { t.pop_back(); t = XjsNlTrim(t); }
    if (t != s && !t.empty()) cands.push_back(t);
    /* `比100M大一点` / `比1G小一些`: 归成严格比较 (`大于100M` / `小于1G`) 再验 ——
       `一点/一些/点儿/点/些/多/少` 是语气词, 没有确定量可加 (口径: 不猜), 方向照用户写的。
       这一改排在候选最前 = 优先按"比较"读 */
    {
        static const wchar_t* const HEDGE[] = { L"得多", L"一点", L"一些", L"点儿", L"点", L"些", L"不少", L"多", L"少", NULL };
        std::wstring b = s;
        /* `大小比1G还大` / `体积比500M小`: 标签 + `比` 连写 —— 标签档不吃 `比`, `比` 那支
           只认句首; 把标签剥掉再走 `比` 改写 (2026-10-24 语料) */
        {
            static const wchar_t* const SZLBL[] = {
                L"文件大小", L"占用空间", L"所占空间", L"大小", L"体积", L"尺寸", L"占用", L"空间", NULL };
            for (const wchar_t* const* p = SZLBL; *p; p++) {
                const size_t ln = wcslen(*p);
                if (b.size() > ln && b.compare(0, ln, *p) == 0 && b.compare(ln, 1, L"比") == 0) { b = b.substr(ln); break; }
            }
        }
        if (b.size() > 3 && b.compare(0, 1, L"比") == 0) {
            size_t mk = std::wstring::npos;
            bool big = false;
            for (size_t at = b.size(); at-- > 1 && mk == std::wstring::npos;) {
                if (b[at] != L'大' && b[at] != L'小') continue;
                std::wstring rest = b.substr(at + 1);
                bool ok = rest.empty();
                for (const wchar_t* const* hp = HEDGE; !ok && *hp; hp++) {
                    const size_t n = wcslen(*hp);
                    if (rest.size() >= n && _wcsnicmp(rest.c_str(), *hp, n) == 0) { rest = rest.substr(n); ok = true; break; }
                }
                if (!ok && !rest.empty() && rest[0] == L'的') { ok = true; rest.clear(); }   /* `比X大的文件`: 没有语气词 */
                if (!ok) continue;
                /* 语气词后面还挂着 `的文件` 一类尾巴 = 这一刀照样成立 (`比100M大一点的文件`) */
                if (!rest.empty() && rest[0] != L'的') continue;
                mk = at;
                big = (b[at] == L'大');
            }
            if (mk != std::wstring::npos && mk > 1) {
                std::wstring left = XjsNlTrim(b.substr(1, mk - 1));   /* `比` 后面到 大/小 之前 = 那个值 */
                while (!left.empty() && (left.back() == L'还' || left.back() == L'要')) {   /* `比1G还大` */
                    left.pop_back();
                    left = XjsNlTrim(left);
                }
                while (!left.empty() && left.back() == L'的') { left.pop_back(); left = XjsNlTrim(left); }
                if (!left.empty()) cands.insert(cands.begin(), (big ? L"大于" : L"小于") + left);
            }
        }
    }
    for (const auto& c : cands) {
        if (XjsAiSizeHasPred(XjsNlSizeSql("Size", c))) {
            out->dim = XQD_SIZE; out->value = XjsAiStripTailDe(c); out->pin = -1; return true;
        }
        if (!XjsNlScoreSql("Score", c).empty()) {
            /* 尾上挂着 `的+类型词` 时不由本档整句认领: `没有评分的文件` 的评分分支把 `的文件`
               一起咽进值, 执行词只剩 `Score = 0` —— 目录也跟着命中 (对照 `没有评分的文件夹` 之所以
               正确，只是因为评分档认不出那一串才让位)。让位给 ⑫ 尾段层, 由它补出类型词那一颗
               (2026-10-29 真实语料) */
            size_t ts = 0;
            int isDir = 0;
            if (XjsNlTypeTail(c, &ts, &isDir) && ts > 1 && c[ts - 1] == L'的') {
                const std::wstring head = XjsAiStripTailDe(XjsNlTrim(c.substr(0, ts - 1)));
                if (!head.empty() && !XjsNlScoreSql("Score", head).empty()) return false;
            }
            out->dim = XQD_SCORE; out->value = XjsAiStripTailDe(c); out->pin = -1; return true;
        }
    }
    return false;
}

/* ==================== 子句 → 条件 ==================== */
/* `大小不限` / `不限大小` / `大小都行` 族 = **不产尺寸条件** (只留后面的类型/格式尾)。
   为什么要有这一档: ⑬ 的尾段修饰词表把 `大`/`小` 当模糊档位词, `大小不限的文件` 会先被
   拆成 `大` + `小` 两条尺寸条件 (互相矛盾, 恒空), 再剩个 `不限的文件` (2026-10-20 审计)。
   `大小` 两字在这里是**标签**, 不是一个档位词, 必须在尾段修饰词之前认领。 */
bool XjsAiTrySizeAny(const std::wstring& s, std::vector<XjsNlAiCond>* out, bool* recognized) {
    if (recognized) *recognized = false;
    static const wchar_t* const ANYW[] = {
        L"不限大小", L"大小不限", L"任意大小", L"大小任意", L"无论大小", L"大小不论",
        L"大小都行", L"大小都可以", L"大小都成", L"大小都中", L"大小随便", L"大小随意",
        L"不限尺寸", L"尺寸不限", L"不限体积", L"体积不限",
        /* 否定式同族 (`无大小限制/大小没有限制`): 直连档 ANYW 同批补了, 这张整词表同步
           —— 这里是整词相等判, 把直连档那批否定形照搬 (2026-11-13 审计) */
        L"无大小限制", L"大小无限制", L"大小没有限制", L"没有大小限制", L"大小不限制", L"不限制大小",
        L"无尺寸限制", L"尺寸无限制", L"尺寸没有限制", L"没有尺寸限制", L"尺寸不限制", L"不限制尺寸",
        L"无体积限制", L"体积无限制", L"体积没有限制", L"没有体积限制", L"体积不限制", L"不限制体积",
        NULL
    };
    std::wstring head = s, tail;
    size_t ts = 0;
    int d = 0;
    if (XjsNlTypeTail(s, &ts, &d) && ts > 0 && s[ts - 1] == L'的') {
        head = XjsNlTrim(s.substr(0, ts - 1));
        tail = XjsNlTrim(s.substr(ts));
    }
    head = XjsNlTrim(XjsAiNormHead(head));
    for (const wchar_t* const* p = ANYW; *p; p++) {
        if (_wcsicmp(head.c_str(), *p) != 0) continue;
        if (recognized) *recognized = true;
        if (tail.empty()) return false;        /* 只写"大小不限"= 没有可筛的对象, 读不懂 */
        XjsNlAiCond e;
        /* 对象尾是纯类型词 (`大小不限的文件`) → `@分类:` 颗 (2026-11-13 用户口径越界收口) */
        if (!XjsAiTypeCondOf(tail, &e)) { e.dim = XQD_EXT; e.value = tail; e.pin = -1; }
        XjsAiPush(out, e);
        return true;
    }
    return false;
}
/* ==================== 整数列两档: 层数 / 目录计数 (2026-11-04 引擎扩列) ====================
 * 引擎新补的 Depth 与五列子项计数都是**现算的纯整数**, 说它们是"人话维度"要同时满足三条:
 *   ① 值必须由本模块的解析器 (`XjsNlDepthSql` / `XjsNlDocCountSql`) 真认得 —— 判据只有一份;
 *   ② 层数必须带**层/级**这一族的字 (`3` 裸数字照旧归大小, 不许被读成第 3 层);
 *   ③ 切点两侧都得自己成立 (前面是别的条件, 后面是类型词/别的条件), 与尺寸/评分同一条纪律。
 * 形状:
 *   `第三层的文件夹` / `深度大于2的文件夹` / `三层以内的目录`   ← 层数 + 的 + 类型
 *   `子文件数大于100的文件夹` / `子树文件数=0的目录`            ← 目录计数 + 的 + 类型
 *   `C盘一级目录` / `第三层子文件夹`                            ← 前缀条件 + 层数短语 (无 `的`)
 * 归 `@包含:` 那一族的说法 (`子文件夹超过10个`) **不在这里**: 它没有点名哪一列, 走逐子项计数 */
static bool XjsAiHasDepthWord(const std::wstring& s) {
    return s.find(L'层') != std::wstring::npos || s.find(L'级') != std::wstring::npos ||
           s.find(L"深度") != std::wstring::npos;
}
bool XjsAiTryIntDim(const std::wstring& s, std::vector<XjsNlAiCond>* out, const XjsAiCtx& cx) {
    /* 切点两侧各自解析; 任何一侧读出排序/统计/包含/分组 = 这一刀不成立 (那些档自带句子结构) */
    const auto pushAt = [&](const std::wstring& pre, int dim, const std::wstring& val,
                            const std::wstring& rest) -> bool {
        std::vector<XjsNlAiCond> preConds;
        if (!pre.empty()) {
            if (!XjsAiParseClause(pre, &preConds, cx.Next()) || preConds.empty()) return false;
            for (const auto& c : preConds)
                if (c.dim == XQD_SORT || c.dim == XQD_STAT || c.dim == XQD_CONTAIN ||
                    c.dim == XQD_GROUP) return false;
        }
        std::vector<XjsNlAiCond> restConds;
        if (!rest.empty()) {
            if (!XjsAiParseClause(rest, &restConds, cx.Next()) || restConds.empty()) return false;
            for (const auto& c : restConds)
                if (c.dim == XQD_SORT || c.dim == XQD_STAT || c.dim == XQD_CONTAIN ||
                    c.dim == XQD_GROUP) return false;
        }
        for (const auto& c : preConds) XjsAiPush(out, c);
        XjsNlAiCond c;
        c.dim = dim;
        c.value = val;
        c.pin = -1;
        XjsAiPush(out, c);
        for (const auto& e : restConds) XjsAiPush(out, e);
        return true;
    };
    /* ① `数量说法 + 的 + 其余` (最常见的形状) */
    for (size_t at = s.find(L'的'); at != std::wstring::npos; at = s.find(L'的', at + 1)) {
        const std::wstring pre = XjsNlTrim(s.substr(0, at));
        const std::wstring rest = XjsNlTrim(s.substr(at + 1));
        if (pre.empty() || rest.empty()) continue;
        if (XjsAiHasDepthWord(pre) && !XjsNlDepthSql(pre).empty() &&
            pushAt(L"", XQD_DEPTH, pre, rest)) return true;
        /* `子文件数为0但子目录数大于0`：两段目录计数各自点名了列，合成两颗 AND 条件；
           任一截读不出列限定就交回原路，不猜。 */
        static const wchar_t* const JOIN[] = { L"但是", L"但", L"并且", L"而且", L"且", NULL };
        bool both = false;
        for (const wchar_t* const* j = JOIN; *j && !both; j++) {
            const size_t p = pre.find(*j);
            if (p == std::wstring::npos) continue;
            const std::wstring l = XjsNlTrim(pre.substr(0, p));
            const std::wstring r = XjsNlTrim(pre.substr(p + wcslen(*j)));
            if (l.empty() || r.empty() || XjsNlDocCountSql(l).empty() || XjsNlDocCountSql(r).empty()) continue;
            std::vector<XjsNlAiCond> rc;
            if (!XjsAiParseClause(rest, &rc, cx.Next()) || rc.empty()) continue;
            XjsNlAiCond c1, c2;
            c1.dim = XQD_DOCCOUNT; c1.value = l; c1.pin = -1;
            c2.dim = XQD_DOCCOUNT; c2.value = r; c2.pin = -1;
            XjsAiPush(out, c1);
            XjsAiPush(out, c2);
            for (const auto& c : rc) XjsAiPush(out, c);
            both = true;
        }
        if (both) return true;
        if (!XjsNlDocCountSql(pre).empty() && pushAt(L"", XQD_DOCCOUNT, pre, rest)) return true;
    }
    /* ② `前缀条件 + 层数短语`(无 `的`): `C盘一级目录` / `第三层子文件夹` / `二级目录`(前缀为空)。
       尾段形状沿用 XjsAiDepthPhrase (它要求 层/级 后面还站着容器词), 切点从右往左试 */
    for (size_t i = 0; i < s.size(); i++) {
        if (XjsAiMidAsciiWord(s, i)) continue;
        const std::wstring tail = s.substr(i);
        if (!XjsAiDepthPhrase(tail)) continue;
        const size_t e = tail.find_first_of(L"级层");
        if (e == std::wstring::npos) continue;
        const std::wstring dval = tail.substr(0, e + 1);
        std::wstring rest = tail.substr(e + 1);
        while (!rest.empty() && (rest[0] == L'子' || rest[0] == L'次' || rest[0] == L'的'))
            rest.erase(0, 1);
        if (rest.empty() || XjsNlDepthSql(dval).empty()) continue;
        if (pushAt(XjsNlTrim(s.substr(0, i)), XQD_DEPTH, dval, rest)) return true;
    }
    /* ③ 整句就是一句层数说法。**必须有 `层` 这个字, 或点名了 深度/层数/层级/第**:
       `层` 只用于层级 (大小/评分都不用它), 而裸 `N级` 是半截话 (`二级` 可以是缓存等级/考试等级),
       仍归评分档 —— 与 XjsAiDepthPhrase "要求后面站着容器词"同一条口径。
       目录计数**不收整句形**: `文件数超过100` 没有容器、也没说数谁的子项, 让它继续归 `@包含:`
       (那是既有已验收的读法, 在这里抢走等于静默换档) */
    /* ③b 整句就是一句**点名了列**的目录计数 (`子文件数大于100`): 与 `文件数超过100` 不同,
       它说了数谁的子项, 不需要容器词也能落 `ChildFileCount > 100 AND IsDir = 1`。
       只收带列限定前缀的写法 (`子…` / `递归…` / `直接…` / `子树…`), 裸 `文件数` 仍归包含档。 */
    if (!s.empty() && (s[0] == L'子' || s[0] == L'递' || s[0] == L'直' || s[0] == L'总')) {
        if (!XjsNlDocCountSql(s).empty() && pushAt(L"", XQD_DOCCOUNT, s, L"")) return true;
    }
    if (!XjsNlDepthSql(s).empty() &&
        (s.find(L'层') != std::wstring::npos || s.find(L"深度") != std::wstring::npos ||
         s.find(L'第') != std::wstring::npos) &&
        pushAt(L"", XQD_DEPTH, s, L"")) return true;
    return false;
}

/* 分类查询形状命中但名字不在分类词典 (`分类是报告` / `分类是文档和报告`): 字面量读法 =
   替用户猜一个相近分类 —— 铁律"词典里没有的名字 = 红字" (2026-11-11 探针 chkTypeFail)。
   真 = 形状命中且 TypeExprOf 编不出。排除形 (`不属于文档分类`) 有自己的读法闸, 不进这道。
   两处调用: ParseClauseEx 头上 (解析之前拦) + XjsNlAiSplit 终审 (补救梯子捞回来的也算红) */
bool XjsAiTypeQueryUnknown(const std::wstring& s, const std::vector<std::wstring>* types) {
    if (!types || types->empty()) return false;
    std::wstring t = XjsNlTrim(XjsNlStripLeadPhrase(XjsNlScopeStrip(s)));
    static const wchar_t* const LBL[] = { L"文件分类", L"分类", L"类别", L"种类", NULL };
    static const wchar_t* const LEAD[] = { L"属于", L"是", L"为", L"叫", L"：", L":", NULL };
    bool shape = false;
    std::wstring term;
    for (const wchar_t* const* p = LBL; *p && !shape; p++) {
        const size_t n = wcslen(*p);
        if (t.size() <= n || _wcsnicmp(t.c_str(), *p, n) != 0) continue;
        std::wstring rest = XjsNlTrim(t.substr(n));
        for (const wchar_t* const* q = LEAD; *q; q++) {
            const size_t m = wcslen(*q);
            if (rest.size() >= m && _wcsnicmp(rest.c_str(), *q, m) == 0) { rest = XjsNlTrim(rest.substr(m)); break; }
        }
        const size_t de = rest.find(L'的');
        term = (de != std::wstring::npos && de > 0) ? XjsNlTrim(rest.substr(0, de)) : rest;
        shape = !term.empty();
    }
    if (!shape) return false;
    static const wchar_t* const NEG[] = { L"不属于", L"不是", L"不含", L"没有", NULL };
    for (const wchar_t* const* q = NEG; *q; q++) {
        const size_t m = wcslen(*q);
        if (term.size() >= m && _wcsnicmp(term.c_str(), *q, m) == 0) return false;
    }
    std::wstring expr;
    return !XjsAiTypeExprOf(term, types, &expr, false);
}


