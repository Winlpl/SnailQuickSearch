#include "xjs_preview_scrollbar_track.h"

namespace xjs {

void PreviewScrollbarTrack::Begin(int dir, const QPointF& pt, quint64 key) {
    m_dir = dir;
    m_pt = pt;
    m_held = true;
    m_key = key;
}

void PreviewScrollbarTrack::Stop() {
    m_held = false;
    m_key = 0;
    m_dir = 0;
}

}   // namespace xjs
