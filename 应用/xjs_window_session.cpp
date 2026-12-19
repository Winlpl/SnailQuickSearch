#include "xjs_window_session.h"

namespace xjs {

namespace {

ProfileStore& Profiles() {
    return App::Get().profiles;
}

int ProfileIndex(const QString& id) {
    Profiles().EnsureLoaded();
    const auto& items = Profiles().Items();
    for (int i = 0; i < items.size(); ++i)
        if (items[i].id == id) return i;
    return -1;
}

} // namespace

void WindowSession::Initialize(const QString& profileId, bool newProfile) {
    m_profileId = profileId;
    m_newProfile = newProfile;
    Profiles().EnsureLoaded();

    const int pi = ProfileIndex(m_profileId);
    if (pi < 0) return;   /* 宿主应先分配/校验档案；保持默认值不触碰别的档案 */
    WindowProfile& prof = Profiles().Items()[pi];
    m_name = prof.name;
    m_hadProfileConfig = prof.cfgValid;
    if (!prof.cfgValid) {
        prof.cfg = App::Get().winCfg;
        /* 搜索范围是每窗字段，新档案不能从主窗配置继承（否则主窗 scope= 会静默限定所有新窗）。 */
        prof.cfg.scopeDefined = false;
        prof.cfg.scopeOn = false;
        prof.cfg.scope = QJsonArray();
        prof.cfgValid = true;
    }
    m_cfg = prof.cfg;
}

void WindowSession::PersistConfig(const QString& lastSearch) {
    const int pi = ProfileIndex(m_profileId);
    if (pi < 0) return;   /* 档案已先被摘除：不把刚删的档案写回来 */
    m_cfg.lastSearch = lastSearch;
    WindowProfile& prof = Profiles().Items()[pi];
    prof.cfg = m_cfg;
    prof.cfgValid = true;
    Profiles().Save();
}

} // namespace xjs
