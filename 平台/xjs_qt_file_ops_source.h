#pragma once
/*
 * xjs_qt_file_ops_source.h — 文件操作端口的平台适配器
 */
#include "xjs_file_ops_port.h"

namespace xjs {

class QtFileOpsSource final : public FileOpsPort {
public:
    RenameResult Rename(const QString& from, const QString& to) override;
};

} // namespace xjs
