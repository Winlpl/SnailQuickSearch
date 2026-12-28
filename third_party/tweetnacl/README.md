# TweetNaCl (Ed25519 only)

- 来源：https://tweetnacl.cr.yp.to/20140427/ （2014-04-27 版本，公有领域）
- 用途：宿主启动时校验官方插件目录与商城包的 Ed25519 签名，避免引入 OpenSSL 运行库依赖。
- 宿主只调用 `crypto_sign_open` 做验签；`randombytes` 在 `核心/xjs_plugin_signature.cpp` 里给了不会被调用的空实现，只为满足链接。
- 签名私钥不在仓库内；仓库只保存公开的 Ed25519 公钥（`tools/sign_plugin.py` 与 `核心/xjs_plugin_signature.cpp` 同一份）。