#include "xjs_qt_file_ops_source.h"

#include "xjs_fileops.h"

namespace xjs {

RenameResult QtFileOpsSource::Rename(const QString& from, const QString& to) {
    return RenamePath(from, to);
}

} // namespace xjs
