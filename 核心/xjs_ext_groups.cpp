#include "xjs_ext_groups.h"

#include <QHash>
#include <QSet>

namespace xjs {
namespace {

/* 格式分组表：组名（同义词）→ 真实后缀。数据保持参照实现的“首命中即回”顺序。
   后缀一律小写；显示器/输入层的大小写差异在查询前折掉。 */
struct ExtGroup {
    const char* const* keys;
    const char* const* exts;
};

static const char* const G_IMG[] = {
    "图片",
    "图像",
    "照片",
    "相片",
    "图片格式",
    "图像格式",
    "图",
    "图文件",
    "图片文件",
    "图像文件",
    "照片文件",
    "相片文件",
    "截图",
    "截图文件",
    "图画",
    "图片类",
    "图像类",
    "截屏",
    "截屏文件",
    "照片类",
    "壁纸",
    "表情包",
    "picture",
    "pictures",
    "image",
    "images",
    "photo",
    "photos",
    "pic",
    "pics",
    nullptr
};
static const char* const E_IMG[] = {
    "jpg",
    "jpeg",
    "png",
    "gif",
    "bmp",
    "webp",
    "tiff",
    "tif",
    "svg",
    "ico",
    "heic",
    "heif",
    "psd",
    "apng",
    "raw",
    "cr2",
    "cr3",
    "nef",
    "arw",
    "dng",
    "orf",
    "rw2",
    nullptr
};
static const char* const G_VID[] = {
    "视频",
    "影片",
    "录像",
    "视频格式",
    "影视",
    "影视文件",
    "片子",
    "短片",
    "视频文件",
    "影片文件",
    "电影",
    "电视剧",
    "剧集",
    "连续剧",
    "动漫",
    "视频档",
    "短视频",
    "小视频",
    "小电影",
    "动画",
    "高清视频",
    "video",
    "videos",
    "movie",
    "movies",
    "film",
    "films",
    "mv",
    "vlog",
    nullptr
};
static const char* const E_VID[] = {
    "mp4",
    "mkv",
    "avi",
    "mov",
    "wmv",
    "flv",
    "webm",
    "m4v",
    "mpg",
    "mpeg",
    "3gp",
    "ts",
    "m2ts",
    "rm",
    "rmvb",
    "vob",
    "ogv",
    nullptr
};
static const char* const G_AUD[] = {
    "音频",
    "音乐",
    "声音",
    "歌曲",
    "歌",
    "音频格式",
    "音乐文件",
    "声音文件",
    "音频文件",
    "歌曲文件",
    "乐曲",
    "音效",
    "录音",
    "背景音乐",
    "配乐",
    "bgm",
    "插曲",
    "原声",
    "原声带",
    "ost",
    "soundtrack",
    "有声书",
    "有声读物",
    "music",
    "audio",
    "song",
    "songs",
    nullptr
};
static const char* const E_AUD[] = {
    "mp3",
    "wav",
    "flac",
    "aac",
    "ogg",
    "wma",
    "m4a",
    "m4b",
    "ape",
    "amr",
    "mid",
    "midi",
    "aiff",
    "opus",
    "alac",
    nullptr
};
static const char* const G_DOC[] = {
    "文档",
    "文稿",
    "文本文档",
    "文字",
    "文档文件",
    "文本文件",
    "文稿文件",
    "文字文件",
    "文章",
    "文档格式",
    "document",
    "documents",
    nullptr
};
static const char* const E_DOC[] = {
    "pdf",
    "doc",
    "docx",
    "txt",
    "md",
    "markdown",
    "rtf",
    "odt",
    "pages",
    "tex",
    nullptr
};
static const char* const G_SHEET[] = {
    "表格",
    "电子表格",
    "工作表",
    "表格文件",
    "表文件",
    "电子表格文件",
    "spreadsheet",
    "spreadsheets",
    nullptr
};
static const char* const E_SHEET[] = {
    "xls",
    "xlsx",
    "csv",
    "ods",
    "et",
    "numbers",
    nullptr
};
static const char* const G_SLIDE[] = {
    "演示",
    "幻灯片",
    "演示文稿",
    "ppt",
    "演示文件",
    "幻灯片文件",
    "ppt文件",
    "演示文档",
    "powerpoint",
    "presentation",
    "presentations",
    nullptr
};
static const char* const E_SLIDE[] = {
    "ppt",
    "pptx",
    "pptm",
    "pps",
    "ppsx",
    "odp",
    "key",
    nullptr
};
static const char* const G_OFF[] = {
    "office",
    "办公",
    "办公文档",
    "办公文件",
    "办公软件",
    "office文档",
    "办公套件",
    nullptr
};
static const char* const E_OFF[] = {
    "doc",
    "docx",
    "xls",
    "xlsx",
    "ppt",
    "pptx",
    "pot",
    "potx",
    nullptr
};
static const char* const G_ZIP[] = {
    "压缩包",
    "压缩文件",
    "归档",
    "压缩",
    "打包",
    "压缩包文件",
    "打包文件",
    "归档文件",
    "归档包",
    "压缩档",
    "archive",
    "archives",
    "compressed",
    nullptr
};
static const char* const E_ZIP[] = {
    "zip",
    "rar",
    "7z",
    "tar",
    "gz",
    "gzip",
    "bz2",
    "xz",
    "z",
    "iso",
    "cab",
    "arj",
    "lz4",
    "zst",
    nullptr
};
static const char* const G_EXE[] = {
    "程序",
    "可执行",
    "可执行文件",
    "应用",
    "软件",
    "软件文件",
    "程序文件",
    "应用程序",
    "应用文件",
    "可执行程序",
    "program",
    "programs",
    "application",
    "applications",
    "software",
    "app",
    nullptr
};
/* 程序/脚本/快捷方式三组的默认后缀按平台取；与 Filter 平台种子、
   自然语言 xjs_nl_ext 同一份口径。Windows 保持原清单，Linux/macOS 取各自可执行/启动器后缀。 */
#if defined(Q_OS_WIN)
static const char* const E_EXE[] = {
    "exe",
    "msi",
    "com",
    "scr",
    "lnk",
    nullptr
};
#elif defined(Q_OS_MACOS)
static const char* const E_EXE[] = {
    "app",
    "dmg",
    "pkg",
    "command",
    "sh",
    "bin",
    nullptr
};
#else
static const char* const E_EXE[] = {
    "elf",
    "sh",
    "appimage",
    "deb",
    "rpm",
    "bin",
    "run",
    "desktop",
    nullptr
};
#endif
static const char* const G_INSTALL[] = {
    "安装包",
    "安装文件",
    "安装程序",
    "installer",
    "setup",
    nullptr
};
static const char* const E_INSTALL[] = {
    "exe",
    "msi",
    "msix",
    "appx",
    "msixbundle",
    "appxbundle",
    "iso",
    "img",
    "com",
    "scr",
    "dmg",
    "pkg",
    "deb",
    "rpm",
    "appimage",
    nullptr
};
static const char* const G_SCRIPT[] = {
    "脚本",
    "批处理",
    "脚本文件",
    "批处理文件",
    "脚本程序",
    "脚本档",
    "script",
    "scripts",
    nullptr
};
#if defined(Q_OS_WIN)
static const char* const E_SCRIPT[] = {
    "bat",
    "cmd",
    "ps1",
    "vbs",
    "sh",
    nullptr
};
#elif defined(Q_OS_MACOS)
static const char* const E_SCRIPT[] = {
    "sh",
    "zsh",
    "bash",
    "command",
    nullptr
};
#else
static const char* const E_SCRIPT[] = {
    "sh",
    "bash",
    "zsh",
    "fish",
    nullptr
};
#endif
static const char* const G_CODE[] = {
    "代码",
    "源码",
    "源代码",
    "程序代码",
    "源码文件",
    "代码文件",
    "程序代码文件",
    "源代码文件",
    "编程文件",
    "程序源码",
    "code",
    "source",
    "sourcecode",
    nullptr
};
static const char* const E_CODE[] = {
    "c",
    "cpp",
    "cc",
    "h",
    "hpp",
    "cs",
    "java",
    "py",
    "js",
    "ts",
    "jsx",
    "tsx",
    "html",
    "htm",
    "css",
    "scss",
    "less",
    "json",
    "xml",
    "yaml",
    "yml",
    "go",
    "rs",
    "rb",
    "php",
    "swift",
    "kt",
    "sql",
    "lua",
    nullptr
};
static const char* const G_FONT[] = {
    "字体",
    "字体文件",
    "字型",
    "字库",
    "font",
    "fonts",
    nullptr
};
static const char* const E_FONT[] = {
    "ttf",
    "otf",
    "woff",
    "woff2",
    "ttc",
    "fon",
    nullptr
};
static const char* const G_EBOOK[] = {
    "电子书",
    "电纸书",
    "电子书文件",
    "电子书籍",
    "电子书格式",
    "书",
    "书籍",
    "ebook",
    "ebooks",
    nullptr
};
static const char* const E_EBOOK[] = {
    "epub",
    "mobi",
    "azw",
    "azw3",
    "fb2",
    "djvu",
    "lit",
    nullptr
};
static const char* const G_SUB[] = {
    "字幕",
    "字幕文件",
    "字幕档",
    "subtitle",
    "subtitles",
    nullptr
};
static const char* const E_SUB[] = {
    "srt",
    "ass",
    "ssa",
    "sub",
    "vtt",
    "smi",
    nullptr
};
static const char* const G_LOG[] = {
    "日志",
    "日志文件",
    "记录文件",
    "运行记录",
    "日志档",
    "运行日志",
    "错误日志",
    "调试日志",
    "系统日志",
    "输出日志",
    "log",
    "logs",
    nullptr
};
static const char* const E_LOG[] = {
    "log",
    nullptr
};
static const char* const G_TMP[] = {
    "临时文件",
    "缓存",
    "临时",
    "缓存文件",
    "缓存档",
    "临时档",
    "temporary",
    nullptr
};
static const char* const E_TMP[] = {
    "tmp",
    "temp",
    "bak",
    "cache",
    "swp",
    "db-journal",
    nullptr
};
static const char* const G_LINK[] = {
    "快捷方式",
    "链接",
    "链接文件",
    "快捷方式文件",
    "快捷方式档",
    "shortcut",
    "shortcuts",
    "link",
    "links",
    nullptr
};
#if defined(Q_OS_WIN)
static const char* const E_LINK[] = {
    "lnk",
    "url",
    nullptr
};
#elif defined(Q_OS_MACOS)
static const char* const E_LINK[] = {
    "webloc",
    "url",
    nullptr
};
#else
static const char* const E_LINK[] = {
    "desktop",
    "url",
    nullptr
};
#endif
static const char* const G_WORD[] = {
    "word",
    "word文档",
    "word文件",
    "微软word",
    nullptr
};
static const char* const E_WORD[] = {
    "doc",
    "docx",
    "docm",
    "dot",
    "dotx",
    "rtf",
    "odt",
    "pages",
    "wps",
    nullptr
};
static const char* const G_EXCEL[] = {
    "excel",
    "excel表格",
    "excel文件",
    nullptr
};
static const char* const E_EXCEL[] = {
    "xls",
    "xlsx",
    "xlsm",
    "xlsb",
    "xlt",
    "xltx",
    "csv",
    "ods",
    "et",
    "numbers",
    nullptr
};
static const char* const G_PY[] = {
    "python",
    "python3",
    "python文件",
    nullptr
};
static const char* const E_PY[] = {
    "py",
    "pyw",
    "pyi",
    "ipynb",
    nullptr
};
static const char* const G_JS[] = {
    "javascript",
    "node",
    "nodejs",
    "node.js",
    "react",
    nullptr
};
static const char* const E_JS[] = {
    "js",
    "jsx",
    "mjs",
    "cjs",
    "ts",
    "tsx",
    "mts",
    "cts",
    nullptr
};
static const char* const G_TS[] = {
    "typescript",
    "ts代码",
    nullptr
};
static const char* const E_TS[] = {
    "ts",
    "tsx",
    "mts",
    "cts",
    nullptr
};
static const char* const G_CPP[] = {
    "cplusplus",
    "cplusplus代码",
    "c语言",
    nullptr
};
static const char* const E_CPP[] = {
    "c",
    "cpp",
    "cc",
    "cxx",
    "h",
    "hpp",
    "hxx",
    "inl",
    nullptr
};
static const char* const G_CS[] = {
    "csharp",
    "csharp代码",
    nullptr
};
static const char* const E_CS[] = {
    "cs",
    "csx",
    nullptr
};
static const char* const G_APK[] = {
    "android",
    "安卓",
    "apk安装包",
    nullptr
};
static const char* const E_APK[] = {
    "apk",
    "aab",
    "apks",
    "xapk",
    nullptr
};
static const char* const G_ANIM[] = {
    "动图",
    "动图文件",
    "动态图片",
    nullptr
};
static const char* const E_ANIM[] = {
    "gif",
    "webp",
    "apng",
    "mng",
    nullptr
};
static const char* const G_TEXT[] = {
    "文本",
    "纯文本",
    "文本类",
    nullptr
};
static const char* const E_TEXT[] = {
    "txt",
    "md",
    "markdown",
    "rtf",
    "tex",
    "log",
    "ini",
    "cfg",
    "conf",
    nullptr
};
static const char* const G_SCAN[] = {
    "扫描件",
    "扫描文件",
    "扫描图片",
    "发票",
    nullptr
};
static const char* const E_SCAN[] = {
    "pdf",
    "jpg",
    "jpeg",
    "png",
    "tif",
    "tiff",
    "bmp",
    nullptr
};
static const char* const G_LOSS[] = {
    "无损音乐",
    "无损音频",
    "无损",
    nullptr
};
static const char* const E_LOSS[] = {
    "flac",
    "wav",
    "ape",
    "aiff",
    "alac",
    nullptr
};
static const char* const G_PSD[] = {
    "photoshop",
    "psd源文件",
    nullptr
};
static const char* const E_PSD[] = {
    "psd",
    "psb",
    nullptr
};
static const char* const G_TEX[] = {
    "latex",
    "tex文件",
    nullptr
};
static const char* const E_TEX[] = {
    "tex",
    "latex",
    "sty",
    "cls",
    "bib",
    nullptr
};
static const char* const G_DOCKER[] = {
    "docker",
    "dockerfile",
    nullptr
};
static const char* const E_DOCKER[] = {
    "yml",
    "yaml",
    "json",
    "sh",
    "toml",
    "dockerfile",
    nullptr
};
static const char* const G_NOTEPAD[] = {
    "notepad",
    "记事本",
    nullptr
};
static const char* const E_NOTEPAD[] = {
    "txt",
    "log",
    "ini",
    "cfg",
    "md",
    nullptr
};
static const char* const G_WEB[] = {
    "网页",
    "网页文件",
    "网页格式",
    "前端",
    "前端文件",
    "前端代码",
    "web",
    "website",
    "webpage",
    "webpages",
    nullptr
};
static const char* const E_WEB[] = {
    "html",
    "htm",
    "mhtml",
    "mht",
    "webarchive",
    "xhtml",
    nullptr
};
static const char* const G_DB[] = {
    "数据库",
    "数据库文件",
    "数据文件",
    "database",
    "databases",
    nullptr
};
static const char* const E_DB[] = {
    "db",
    "db3",
    "sqlite",
    "sqlite3",
    "mdb",
    "accdb",
    "dbf",
    "frm",
    "ibd",
    "myd",
    "myi",
    nullptr
};
static const char* const G_DESIGN[] = {
    "设计图",
    "设计文件",
    "设计稿",
    "设计源文件",
    "设计",
    "design",
    "designs",
    nullptr
};
static const char* const E_DESIGN[] = {
    "psd",
    "ai",
    "indd",
    "sketch",
    "fig",
    "xd",
    "cdr",
    "dwg",
    "dxf",
    "afdesign",
    "afphoto",
    nullptr
};
static const char* const G_3D[] = {
    "3d",
    "3d模型",
    "3d文件",
    "三维",
    "三维模型",
    "三维文件",
    "模型",
    "模型文件",
    "3dmodel",
    "3dmodels",
    nullptr
};
static const char* const E_3D[] = {
    "obj",
    "fbx",
    "stl",
    "blend",
    "max",
    "ma",
    "mb",
    "c4d",
    "3ds",
    "gltf",
    "glb",
    "usd",
    "usdz",
    nullptr
};
static const char* const G_TORRENT[] = {
    "种子",
    "种子文件",
    "bt",
    "bt文件",
    "torrent",
    "torrents",
    "磁力",
    "磁力链接",
    "磁力链",
    "magnet",
    nullptr
};
static const char* const E_TORRENT[] = {
    "torrent",
    nullptr
};
static const char* const G_CONF[] = {
    "配置文件",
    "配置",
    "设置文件",
    nullptr
};
static const char* const E_CONF[] = {
    "ini",
    "cfg",
    "conf",
    "config",
    "json",
    "yaml",
    "yml",
    "toml",
    "xml",
    "properties",
    "env",
    nullptr
};
static const char* const G_CERT[] = {
    "证书",
    "证书文件",
    "数字证书",
    "certificate",
    "certificates",
    nullptr
};
static const char* const E_CERT[] = {
    "crt",
    "cer",
    "pem",
    "pfx",
    "p12",
    "der",
    "p7b",
    nullptr
};
static const char* const G_KEY[] = {
    "密钥",
    "密钥文件",
    "私钥",
    "公钥",
    nullptr
};
static const char* const E_KEY[] = {
    "key",
    "pem",
    "p12",
    "pfx",
    "asc",
    "gpg",
    "pgp",
    nullptr
};
static const char* const G_VHD[] = {
    "虚拟磁盘",
    "虚拟硬盘",
    "虚拟磁盘文件",
    "vhd文件",
    "虚拟盘",
    "虚拟机镜像",
    "虚拟机磁盘",
    "虚拟机硬盘",
    nullptr
};
static const char* const E_VHD[] = {
    "vhd",
    "vhdx",
    "vmdk",
    "vdi",
    "qcow",
    "qcow2",
    nullptr
};
static const char* const G_ISO[] = {
    "镜像",
    "镜像文件",
    "系统镜像",
    "光盘镜像",
    "光盘映像",
    "系统映像",
    "iso文件",
    nullptr
};
static const char* const E_ISO[] = {
    "iso",
    "img",
    "bin",
    "cue",
    "nrg",
    "mdf",
    "mds",
    "toast",
    nullptr
};
static const char* const G_JAR[] = {
    "jar包",
    "java包",
    "java归档",
    nullptr
};
static const char* const E_JAR[] = {
    "jar",
    "war",
    "ear",
    nullptr
};
static const char* const G_WPS[] = {
    "wps文档",
    "wps文件",
    "wps表格",
    "wps演示",
    nullptr
};
static const char* const E_WPS[] = {
    "wps",
    "et",
    "dps",
    nullptr
};
static const char* const G_ICON[] = {
    "图标",
    "图标文件",
    "图标库",
    "icon",
    "icons",
    nullptr
};
static const char* const E_ICON[] = {
    "ico",
    "icns",
    "cur",
    "ani",
    nullptr
};
static const char* const G_DRV[] = {
    "驱动程序",
    "驱动文件",
    "驱动包",
    "driver",
    "drivers",
    nullptr
};
static const char* const E_DRV[] = {
    "sys",
    "inf",
    "drv",
    "cat",
    "ocx",
    "cpl",
    "dll",
    nullptr
};
static const char* const G_BACKUP[] = {
    "备份",
    "备份文件",
    "备份包",
    "backup",
    "backups",
    "存档文件",
    nullptr
};
static const char* const E_BACKUP[] = {
    "bak",
    "backup",
    "old",
    "acr",
    "tbi",
    "wbcat",
    "001",
    "002",
    "003",
    nullptr
};
static const char* const G_MIND[] = {
    "思维导图",
    "思维导图文件",
    "脑图",
    "脑图文件",
    "mindmap",
    "mindmaps",
    "xmind",
    nullptr
};
static const char* const E_MIND[] = {
    "xmind",
    "mm",
    "mmp",
    "kmm",
    "opml",
    "emmx",
    "freemind",
    nullptr
};
static const char* const G_CAD[] = {
    "图纸",
    "工程图",
    "机械图",
    "建筑图",
    "cad",
    "cad图纸",
    "cad文件",
    "平面图",
    nullptr
};
static const char* const E_CAD[] = {
    "dwg",
    "dxf",
    "dwf",
    "dwt",
    "dws",
    "step",
    "stp",
    "iges",
    "igs",
    "skp",
    "prt",
    "asm",
    "slprt",
    nullptr
};
static const char* const G_MAIL[] = {
    "邮件",
    "邮件文件",
    "mail",
    "mails",
    "eml",
    nullptr
};
static const char* const E_MAIL[] = {
    "eml",
    "msg",
    "mbox",
    "pst",
    "ost",
    nullptr
};
static const char* const G_REG[] = {
    "注册表",
    "注册表文件",
    "reg文件",
    nullptr
};
static const char* const E_REG[] = {
    "reg",
    nullptr
};
static const char* const G_HELP[] = {
    "帮助文档",
    "帮助文件",
    "帮助",
    "chm",
    "手册",
    nullptr
};
static const char* const E_HELP[] = {
    "chm",
    "hlp",
    nullptr
};
static const char* const G_VEC[] = {
    "矢量图",
    "矢量图文件",
    "矢量文件",
    "vector",
    nullptr
};
static const char* const E_VEC[] = {
    "ai",
    "eps",
    "svg",
    "cdr",
    "wmf",
    "emf",
    nullptr
};
static const char* const G_BMAP[] = {
    "位图",
    "位图文件",
    "bitmap",
    nullptr
};
static const char* const E_BMAP[] = {
    "bmp",
    "dib",
    "tga",
    nullptr
};
static const char* const G_SYSLIB[] = {
    "库文件",
    "程序库",
    "动态库",
    "静态库",
    "动态链接库",
    "库文件格式",
    "程序库格式",
    nullptr
};
static const char* const E_SYSLIB[] = {
    "so",
    "lib",
    "dylib",
    "a",
    "o",
    nullptr
};
static const char* const G_PLUGIN[] = {
    "插件",
    "插件文件",
    "浏览器插件",
    "扩展插件",
    nullptr
};
static const char* const E_PLUGIN[] = {
    "xpi",
    "crx",
    "vsix",
    "wgt",
    nullptr
};
static const char* const G_RING[] = {
    "铃声",
    "铃声文件",
    "手机铃声",
    nullptr
};
static const char* const E_RING[] = {
    "m4r",
    "mmf",
    nullptr
};
static const char* const G_CONTACT[] = {
    "联系人",
    "联系人文件",
    "通讯录",
    "通讯录文件",
    nullptr
};
static const char* const E_CONTACT[] = {
    "vcf",
    "vcard",
    nullptr
};
static const char* const G_CAL[] = {
    "日历",
    "日历文件",
    "日程表",
    "日程文件",
    nullptr
};
static const char* const E_CAL[] = {
    "ics",
    "vcs",
    nullptr
};
static const char* const G_EDITPRJ[] = {
    "剪辑工程",
    "剪辑工程文件",
    "视频工程",
    "视频工程文件",
    nullptr
};
static const char* const E_EDITPRJ[] = {
    "prproj",
    "aep",
    "aepx",
    "drp",
    "veg",
    "fcpxml",
    "mlt",
    nullptr
};
static const char* const G_LRC[] = {
    "歌词",
    "歌词文件",
    "lyrics",
    nullptr
};
static const char* const E_LRC[] = {
    "lrc",
    "kar",
    nullptr
};

static const ExtGroup kExtGroups[] = {
    { G_IMG, E_IMG },
    { G_VID, E_VID },
    { G_AUD, E_AUD },
    { G_DOC, E_DOC },
    { G_SHEET, E_SHEET },
    { G_SLIDE, E_SLIDE },
    { G_OFF, E_OFF },
    { G_ZIP, E_ZIP },
    { G_EXE, E_EXE },
    { G_INSTALL, E_INSTALL },
    { G_SCRIPT, E_SCRIPT },
    { G_CODE, E_CODE },
    { G_FONT, E_FONT },
    { G_EBOOK, E_EBOOK },
    { G_SUB, E_SUB },
    { G_LOG, E_LOG },
    { G_TMP, E_TMP },
    { G_LINK, E_LINK },
    { G_WORD, E_WORD },
    { G_EXCEL, E_EXCEL },
    { G_PY, E_PY },
    { G_JS, E_JS },
    { G_TS, E_TS },
    { G_CPP, E_CPP },
    { G_CS, E_CS },
    { G_APK, E_APK },
    { G_ANIM, E_ANIM },
    { G_TEXT, E_TEXT },
    { G_SCAN, E_SCAN },
    { G_LOSS, E_LOSS },
    { G_PSD, E_PSD },
    { G_TEX, E_TEX },
    { G_DOCKER, E_DOCKER },
    { G_NOTEPAD, E_NOTEPAD },
    { G_WEB, E_WEB },
    { G_DB, E_DB },
    { G_DESIGN, E_DESIGN },
    { G_3D, E_3D },
    { G_TORRENT, E_TORRENT },
    { G_CONF, E_CONF },
    { G_CERT, E_CERT },
    { G_KEY, E_KEY },
    { G_VHD, E_VHD },
    { G_ISO, E_ISO },
    { G_JAR, E_JAR },
    { G_WPS, E_WPS },
    { G_ICON, E_ICON },
    { G_DRV, E_DRV },
    { G_BACKUP, E_BACKUP },
    { G_MIND, E_MIND },
    { G_CAD, E_CAD },
    { G_MAIL, E_MAIL },
    { G_REG, E_REG },
    { G_HELP, E_HELP },
    { G_VEC, E_VEC },
    { G_BMAP, E_BMAP },
    { G_SYSLIB, E_SYSLIB },
    { G_PLUGIN, E_PLUGIN },
    { G_RING, E_RING },
    { G_CONTACT, E_CONTACT },
    { G_CAL, E_CAL },
    { G_EDITPRJ, E_EDITPRJ },
    { G_LRC, E_LRC },
};

struct ExtGroupIndex {
    QHash<QString, QStringList> byKey;
    QSet<QString> allExts;
    ExtGroupIndex() {
        for (const ExtGroup& g : kExtGroups) {
            QStringList exts;
            for (const char* const* e = g.exts; *e; ++e)
                exts << QString::fromUtf8(*e).toLower();
            for (const char* const* k = g.keys; *k; ++k) {
                const QString key = QString::fromUtf8(*k).toLower();
                /* 参照表里允许历史重复键：先登记的组赢，后组不覆盖。 */
                if (!byKey.contains(key)) byKey.insert(key, exts);
            }
            for (const QString& e : exts) allExts.insert(e);
        }
    }
};

const ExtGroupIndex& Index() {
    static const ExtGroupIndex index;
    return index;
}

} // namespace

bool ExtGroupExtensions(const QString& word, QStringList* extensions) {
    QString key = word.trimmed().toLower();
    key.replace(QStringLiteral("c++"), QStringLiteral("cplusplus"));
    key.replace(QStringLiteral("c#"), QStringLiteral("csharp"));
    const auto it = Index().byKey.constFind(key);
    if (it == Index().byKey.constEnd()) return false;
    if (extensions) *extensions = it.value();
    return true;
}

bool IsExtGroupWord(const QString& word) {
    QStringList ignored;
    return ExtGroupExtensions(word, &ignored);
}

bool IsKnownExtensionToken(const QString& token) {
    const QString t = NormalizeExtensionToken(token);
    return !t.isEmpty() && Index().allExts.contains(t);
}

QString NormalizeExtensionToken(const QString& token) {
    QString t = token.trimmed();
    /* 引号包裹 (`"pdf"` / `.PDF` / `*.pdf`): 只剥最外层，不把值中间的点当修饰。 */
    const QChar first = t.isEmpty() ? QChar() : t.front();
    const QChar last = t.isEmpty() ? QChar() : t.back();
    if (t.size() >= 2 &&
        ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
         (first == QLatin1Char('\'') && last == QLatin1Char('\''))))
        t = t.mid(1, t.size() - 2);
    while (t.startsWith(QLatin1Char('*'))) t.remove(0, 1);
    while (t.startsWith(QLatin1Char('.'))) t.remove(0, 1);
    while (t.endsWith(QLatin1Char('.'))) t.chop(1);
    t = t.trimmed().toLower();
    if (t.isEmpty() || t.size() > 12) return QString();
    for (const QChar c : t) {
        const bool alnum = (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
                           (c >= QLatin1Char('0') && c <= QLatin1Char('9'));
        const bool listChar = (c == QLatin1Char('_') || c == QLatin1Char('-'));
        if (!alnum && !listChar) return QString();
    }
    return t;
}

QStringList ExtensionGroupPresetWords() {
    return {
        QStringLiteral("图片"), QStringLiteral("视频"), QStringLiteral("音频"),
        QStringLiteral("文档"), QStringLiteral("表格"), QStringLiteral("压缩包"),
        QStringLiteral("程序"), QStringLiteral("代码"), QStringLiteral("字体"),
        QStringLiteral("电子书"), QStringLiteral("字幕")
    };
}

} // namespace xjs

