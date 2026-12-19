#pragma once
/*
 * xjs_file_ops_port.h — 文件操作端口（跨平台窄口）
 *
 * 搜索窗只通过此端口提交改名请求；平台适配器实现真实的同卷改名与错误分类，
 * 界面库不再直接引用平台实现符号。
 */
#include <QString>

#include "xjs_fileops.h"

namespace xjs {

class FileOpsPort {
public:
    virtual ~FileOpsPort() = default;
    virtual RenameResult Rename(const QString& from, const QString& to) = 0;
};

/* 宿主启动期注入；未注入时改名返回 Other，不触碰文件。 */
void SetFileOpsPort(FileOpsPort* port);
RenameResult RenamePathViaPort(const QString& from, const QString& to);

} // namespace xjs
