#include "xjs_plugin_signature.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <vector>

extern "C" {
#include "../third_party/tweetnacl/tweetnacl.h"
}

/* TweetNaCl 的签名实现自带 keypair 生成，会引用 randombytes；宿主只做验签，不生成密钥。
   保留一个空实现满足链接（不会被调用）。 */
extern "C" void randombytes(unsigned char*, unsigned long long) {}

namespace xjs {
namespace {

const char kPublicKeyHex[] =
    "ab97cfbbf0d49eee98e3f3fa57c39e3155e8da457249bf1ce14dd484c713151b";
const char kTreePrefix[] = "XJS-PLUGIN-TREE-V1";
const char kPackagePrefix[] = "XJS-PLUGIN-PACKAGE-V1";

QByteArray HexToBytes(const QByteArray& hex) {
    return QByteArray::fromHex(hex.trimmed());
}

bool IsExcludedRel(const QString& rel) {
    if (rel.isEmpty()) return true;
    const QString clean = QDir::fromNativeSeparators(rel);
    if (clean == QStringLiteral("签名.json")) return true;
    if (clean.startsWith(QLatin1String("data/")) || clean == QLatin1String("data"))
        return true;
    if (clean.startsWith(QLatin1String("webview2-data/")) || clean == QLatin1String("webview2-data"))
        return true;
    if (clean.startsWith(QLatin1String("__MACOSX/")) || clean == QLatin1String("__MACOSX"))
        return true;
    if (clean == QLatin1String(".DS_Store") ||
        clean.endsWith(QLatin1String("/.DS_Store")))
        return true;
    if (!clean.contains(QLatin1Char('/')) && clean.startsWith(QLatin1String(".xjs_plug_probe_")))
        return true;
    return false;
}

QString FileSha256Lower(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[128 * 1024];
    while (true) {
        const qint64 n = f.read(buf, sizeof(buf));
        if (n < 0) return QString();
        if (n == 0) break;
        hash.addData(QByteArrayView(buf, int(n)));
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool VerifyEd25519(const QByteArray& message, const QByteArray& signature) {
    const QByteArray pk = HexToBytes(QByteArray(kPublicKeyHex));
    if (pk.size() != 32 || signature.size() != 64) return false;
    QByteArray signedMessage;
    signedMessage.reserve(signature.size() + message.size());
    signedMessage.append(signature);
    signedMessage.append(message);
    QByteArray opened(signedMessage.size(), '\0');
    unsigned long long mlen = 0;
    const int rc = crypto_sign_open(
        reinterpret_cast<unsigned char*>(opened.data()), &mlen,
        reinterpret_cast<const unsigned char*>(signedMessage.constData()),
        static_cast<unsigned long long>(signedMessage.size()),
        reinterpret_cast<const unsigned char*>(pk.constData()));
    if (rc != 0) return false;
    if (mlen != static_cast<unsigned long long>(message.size())) return false;
    return opened.left(static_cast<int>(mlen)) == message;
}

bool DecodeSignature(const QString& base64, QByteArray* out) {
    const QString trimmed = base64.trimmed();
    if (trimmed.isEmpty()) return false;
    const QByteArray decoded = QByteArray::fromBase64(
        trimmed.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (decoded.size() != 64) return false;
    *out = decoded;
    return true;
}

} // namespace

bool VerifyOfficialPluginDir(const QString& dir, const QString& id, const QString& version) {
    if (dir.isEmpty() || id.isEmpty() || version.isEmpty()) return false;
    QFile sigFile(QDir(dir).filePath(QStringLiteral("签名.json")));
    if (!sigFile.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(sigFile.readAll());
    if (!doc.isObject()) return false;
    const QJsonObject o = doc.object();
    if (o.value(QStringLiteral("格式")).toInt(0) != 1) return false;
    if (o.value(QStringLiteral("算法")).toString().compare(
            QStringLiteral("Ed25519"), Qt::CaseInsensitive) != 0)
        return false;
    QByteArray signature;
    if (!DecodeSignature(o.value(QStringLiteral("签名")).toString(), &signature)) return false;

    struct Item {
        QByteArray relUtf8;
        QString absPath;
        QString relText;
    };
    std::vector<Item> items;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        if (fi.isSymLink()) continue;
        const QString rel = QDir(dir).relativeFilePath(fi.absoluteFilePath());
        if (IsExcludedRel(rel)) continue;
        items.push_back({ rel.toUtf8(), fi.absoluteFilePath(), rel });
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.relUtf8 < b.relUtf8;
    });

    QByteArray payload;
    payload.append(kTreePrefix);
    payload.append('\n');
    payload.append(id.toUtf8());
    payload.append('\n');
    payload.append(version.toUtf8());
    payload.append('\n');
    for (const Item& item : items) {
        const QString sha = FileSha256Lower(item.absPath);
        if (sha.isEmpty()) return false;
        payload.append(item.relUtf8);
        payload.append('\n');
        payload.append(sha.toLatin1());
        payload.append('\n');
    }
    return VerifyEd25519(payload, signature);
}

bool VerifyOfficialPackage(const QString& id, const QString& version, const QString& platform,
                           const QString& sha256, const QString& signatureBase64) {
    if (id.isEmpty() || version.isEmpty() || platform.isEmpty()) return false;
    const QString digest = sha256.trimmed().toLower();
    if (digest.size() != 64) return false;
    for (const QChar ch : digest) {
        const ushort u = ch.unicode();
        if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
    }
    QByteArray signature;
    if (!DecodeSignature(signatureBase64, &signature)) return false;
    QByteArray payload;
    payload.append(kPackagePrefix);
    payload.append('\n');
    payload.append(id.toUtf8());
    payload.append('\n');
    payload.append(version.toUtf8());
    payload.append('\n');
    payload.append(platform.toUtf8());
    payload.append('\n');
    payload.append(digest.toLatin1());
    payload.append('\n');
    return VerifyEd25519(payload, signature);
}

} // namespace xjs