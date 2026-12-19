#include "xjs_preview_takeover.h"

namespace xjs {

void PreviewTakeover::Reset() {
    m_file = -1;
    m_request = 0;
}

bool PreviewTakeover::BeginFile(int fileId) {
    if (fileId == m_file) return false;
    m_file = fileId;
    m_request = 0;
    return true;
}

void PreviewTakeover::SetRequest(int requestId) {
    m_request = requestId;
}

void PreviewTakeover::ClearRequest() {
    m_request = 0;
}

}   // namespace xjs
