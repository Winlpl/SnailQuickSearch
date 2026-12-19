#include "xjs_at_menu_session.h"

namespace xjs {

void AtMenuSession::BeginOuter(const QString& head, int start) {
    m_head = head;
    m_start = start;
    m_tag = -1;
    m_forced = false;
    m_ctl = false;
}

void AtMenuSession::BeginTag(int tag, bool forced, bool ctl) {
    m_tag = tag;
    m_forced = forced;
    m_ctl = ctl;
    m_start = -1;
    m_head.clear();
}

void AtMenuSession::Close() {
    m_start = -1;
    m_tag = -1;
    m_forced = false;
    m_ctl = false;
}

}   // namespace xjs
