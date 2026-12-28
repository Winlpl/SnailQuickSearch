#pragma once
/*
 * xjs_plugin_signature.h — 官方插件 Ed25519 签名校验
 *
 * 【口径】
 *   1) 插件目录签名：插件根目录的「签名.json」保存 64 字节 Ed25519 签名，
 *      签名内容覆盖「标识/版本/插件根下所有非运行期文件的 相对路径 + SHA256」。
 *      data/、webview2-data/、.trash、临时探针文件与「签名.json」本身不参与签名。
 *   2) 商城包签名：官网平台记录里的「签名」字段保存对
 *      XJS-PLUGIN-PACKAGE-V1 + 标识 + 版本 + 平台 + zip SHA256 的 Ed25519 签名。
 *   只保存公钥；私钥只在仓库外，由 tools/sign_plugin.py 使用，禁止提交。
 */
#include <QString>

namespace xjs {

/* 校验插件目录里的「签名.json」；通过返回 true（官方插件），缺失/篡改/格式错返回 false。 */
bool VerifyOfficialPluginDir(const QString& dir, const QString& id, const QString& version);

/* 校验商城平台记录里的包签名；sha256 为 64 位十六进制、signatureBase64 为 64 字节签名。 */
bool VerifyOfficialPackage(const QString& id, const QString& version, const QString& platform,
                           const QString& sha256, const QString& signatureBase64);

} // namespace xjs