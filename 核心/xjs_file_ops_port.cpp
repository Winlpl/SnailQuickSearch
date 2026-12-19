#include "xjs_file_ops_port.h"

namespace xjs {

namespace {

FileOpsPort* s_fileOpsPort = nullptr;

} // namespace

void SetFileOpsPort(FileOpsPort* port) {
    s_fileOpsPort = port;
}

RenameResult RenamePathViaPort(const QString& from, const QString& to) {
    if (!s_fileOpsPort) {
        RenameResult r;
        r.failure = RenameFailure::Other;
        r.code = -1;
        return r;
    }
    return s_fileOpsPort->Rename(from, to);
}

} // namespace xjs
