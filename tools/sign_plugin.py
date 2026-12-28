#!/usr/bin/env python3
"""蜗牛快搜插件签名工具（Ed25519，仅依赖 Python 标准库）。

官方私钥不放进仓库：用 --key-file 或环境变量 XJS_PLUGIN_SIGN_KEY 指向仓库外文件。
仓库里只保存公钥，用于宿主验签与本地自检。

常用：
  python tools/sign_plugin.py keygen --key-file D:/某处/plugin-signing-key.hex
  python tools/sign_plugin.py sign-plugin <插件目录> --key-file ...
  python tools/sign_plugin.py sign-plugins <plugins 根目录> --key-file ...
  python tools/sign_plugin.py sign-package --id <id> --version <ver> --platform windows --zip <zip> --key-file ...
  python tools/sign_plugin.py verify-plugin <插件目录>
"""
import argparse
import base64
import hashlib
import json
import os
import secrets
import sys
from pathlib import Path, PurePosixPath

# 官方插件签名公钥（可公开；私钥不入库）。
PUBLIC_KEY_HEX = "ab97cfbbf0d49eee98e3f3fa57c39e3155e8da457249bf1ce14dd484c713151b"

TREE_PREFIX = "XJS-PLUGIN-TREE-V1"
PACKAGE_PREFIX = "XJS-PLUGIN-PACKAGE-V1"
SIGN_FILE = "签名.json"

# ---- Ed25519 参考实现（RFC 8032，仅用于生成密钥/签名/自检） ----
_P = 2 ** 255 - 19
_L = 2 ** 252 + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)


def _xrecover(y):
    xx = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P) % _P
    x = pow(xx, (_P + 3) // 8, _P)
    if (x * x - xx) % _P != 0:
        x = (x * _I) % _P
    if x % 2 != 0:
        x = _P - x
    return x


_BY = 4 * pow(5, _P - 2, _P) % _P
_B = (_xrecover(_BY), _BY)


def _edwards(p1, p2):
    x1, y1 = p1
    x2, y2 = p2
    k = _D * x1 * x2 * y1 * y2
    x3 = (x1 * y2 + x2 * y1) * pow(1 + k, _P - 2, _P) % _P
    y3 = (y1 * y2 + x1 * x2) * pow(1 - k, _P - 2, _P) % _P
    return x3, y3


def _scalarmult(point, scalar):
    result = (0, 1)
    addend = point
    while scalar > 0:
        if scalar & 1:
            result = _edwards(result, addend)
        addend = _edwards(addend, addend)
        scalar >>= 1
    return result


def _encodepoint(point):
    x, y = point
    bits = y | ((x & 1) << 255)
    return bits.to_bytes(32, "little")


def _secret_scalar(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    a, _ = _secret_scalar(seed)
    return _encodepoint(_scalarmult(_B, a))


def ed25519_sign(message, seed):
    a, prefix = _secret_scalar(seed)
    pk = public_key(seed)
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _L
    r_enc = _encodepoint(_scalarmult(_B, r))
    k = int.from_bytes(hashlib.sha512(r_enc + pk + message).digest(), "little") % _L
    s = (r + k * a) % _L
    return r_enc + s.to_bytes(32, "little")


def _read_key(path):
    text = Path(path).read_text(encoding="utf-8").strip()
    if text.startswith("{"):
        text = json.loads(text).get("private_key", "").strip()
    raw = bytes.fromhex(text)
    if len(raw) != 32:
        raise ValueError("私钥文件必须是 32 字节 seed 的十六进制（64 个 hex 字符）")
    return raw


def _excluded(rel):
    pure = PurePosixPath(rel)
    parts = pure.parts
    if not parts:
        return True
    if len(parts) == 1 and parts[0] == SIGN_FILE:
        return True
    if parts[0] in ("data", "webview2-data", "__MACOSX"):
        return True
    if parts[-1] == ".DS_Store":
        return True
    if len(parts) == 1 and parts[0].startswith(".xjs_plug_probe_"):
        return True
    return False


def _tree_files(root):
    root = Path(root)
    out = []
    for path in root.rglob("*"):
        if path.is_symlink() or not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if _excluded(rel):
            continue
        out.append((rel, path))
    out.sort(key=lambda item: item[0].encode("utf-8"))
    return out


def _file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def tree_payload(plugin_dir, plugin_id, version):
    lines = [TREE_PREFIX.encode("utf-8"), plugin_id.encode("utf-8"),
             version.encode("utf-8")]
    for rel, path in _tree_files(plugin_dir):
        lines.append(rel.encode("utf-8"))
        lines.append(_file_sha256(path).encode("ascii"))
    return b"\n".join(lines) + b"\n"


def package_payload(plugin_id, version, platform, sha256_hex):
    return (PACKAGE_PREFIX + "\n" + plugin_id + "\n" + version + "\n" +
            platform + "\n" + sha256_hex.lower() + "\n").encode("utf-8")


def _manifest(plugin_dir):
    path = Path(plugin_dir) / "manifest.json"
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    pid = str(data.get("标识", "")).strip()
    ver = str(data.get("版本", "")).strip()
    if not pid or not ver:
        raise ValueError(f"manifest.json 缺少 标识/版本: {path}")
    return pid, ver


def _key_from_args(args):
    key_path = args.key_file or os.environ.get("XJS_PLUGIN_SIGN_KEY", "").strip()
    if not key_path:
        raise ValueError("缺少私钥：请用 --key-file 或环境变量 XJS_PLUGIN_SIGN_KEY 指向仓库外的私钥文件")
    return _read_key(key_path)


def cmd_keygen(args):
    out = Path(args.key_file)
    if out.exists() and not args.force:
        raise FileExistsError(f"私钥文件已存在，拒绝覆盖: {out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    seed = secrets.token_bytes(32)
    out.write_text(seed.hex() + "\n", encoding="utf-8")
    print("private_key_file=" + str(out))
    print("public_key=" + public_key(seed).hex())


def cmd_sign_plugin(args):
    key = _key_from_args(args)
    root = Path(args.plugin_dir)
    pid, ver = _manifest(root)
    sig = ed25519_sign(tree_payload(root, pid, ver), key)
    body = {
        "格式": 1,
        "算法": "Ed25519",
        "签名": base64.b64encode(sig).decode("ascii"),
    }
    (root / SIGN_FILE).write_text(json.dumps(body, ensure_ascii=False, indent=2) + "\n",
                                  encoding="utf-8")
    print(f"signed plugin {pid} v{ver} -> {root / SIGN_FILE}")


def cmd_sign_plugins(args):
    key = _key_from_args(args)
    root = Path(args.plugins_root)
    count = 0
    for d in sorted(root.iterdir(), key=lambda p: p.name):
        if not d.is_dir() or d.name.startswith("."):
            continue
        if not (d / "manifest.json").is_file():
            continue
        pid, ver = _manifest(d)
        sig = ed25519_sign(tree_payload(d, pid, ver), key)
        body = {
            "格式": 1,
            "算法": "Ed25519",
            "签名": base64.b64encode(sig).decode("ascii"),
        }
        (d / SIGN_FILE).write_text(json.dumps(body, ensure_ascii=False, indent=2) + "\n",
                                   encoding="utf-8")
        print(f"signed plugin {pid} v{ver}")
        count += 1
    print(f"signed {count} plugin(s)")
    if count == 0:
        raise SystemExit(2)


def cmd_sign_package(args):
    key = _key_from_args(args)
    digest = _file_sha256(args.zip)
    sig = ed25519_sign(package_payload(args.id, args.version, args.platform, digest), key)
    text = base64.b64encode(sig).decode("ascii")
    if args.out:
        Path(args.out).write_text(text + "\n", encoding="ascii")
    else:
        print(text)


def cmd_verify_plugin(args):
    root = Path(args.plugin_dir)
    pid, ver = _manifest(root)
    sig_path = root / SIGN_FILE
    if not sig_path.is_file():
        print("unsigned")
        raise SystemExit(1)
    obj = json.loads(sig_path.read_text(encoding="utf-8-sig"))
    sig = base64.b64decode(obj.get("签名", ""))
    # 自检：只用仓库里的公钥，不读私钥。
    pk = bytes.fromhex(args.public_key or PUBLIC_KEY_HEX)
    ok = _ed25519_verify(tree_payload(root, pid, ver), sig, pk)
    print(("official" if ok else "invalid") + f" {pid} v{ver}")
    raise SystemExit(0 if ok else 1)


def _ed25519_verify(message, signature, pk):
    if len(signature) != 64 or len(pk) != 32:
        return False
    r_enc = signature[:32]
    s = int.from_bytes(signature[32:], "little")
    if s >= _L:
        return False
    # 解码公钥/ R 点（RFC 8032）。
    def decode_point(enc):
        y = int.from_bytes(enc, "little") & ((1 << 255) - 1)
        sign_bit = enc[31] >> 7
        if y >= _P:
            return None
        xx = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P) % _P
        x = pow(xx, (_P + 3) // 8, _P)
        if (x * x - xx) % _P != 0:
            x = (x * _I) % _P
        if (x * x - xx) % _P != 0:
            return None
        if x % 2 != sign_bit:
            x = _P - x
        return x, y

    A = decode_point(pk)
    R = decode_point(r_enc)
    if A is None or R is None:
        return False
    k = int.from_bytes(hashlib.sha512(r_enc + pk + message).digest(), "little") % _L
    # Check [S]B == R + [k]A.
    lhs = _scalarmult(_B, s)
    rhs = _edwards(R, _scalarmult(A, k))
    return lhs == rhs


def main():
    parser = argparse.ArgumentParser(description="蜗牛快搜插件签名工具")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("keygen")
    p.add_argument("--key-file", required=True)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_keygen)

    p = sub.add_parser("sign-plugin")
    p.add_argument("plugin_dir")
    p.add_argument("--key-file")
    p.set_defaults(func=cmd_sign_plugin)

    p = sub.add_parser("sign-plugins")
    p.add_argument("plugins_root")
    p.add_argument("--key-file")
    p.set_defaults(func=cmd_sign_plugins)

    p = sub.add_parser("sign-package")
    p.add_argument("--id", required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--platform", required=True)
    p.add_argument("--zip", required=True)
    p.add_argument("--key-file")
    p.add_argument("--out")
    p.set_defaults(func=cmd_sign_package)

    p = sub.add_parser("verify-plugin")
    p.add_argument("plugin_dir")
    p.add_argument("--public-key")
    p.set_defaults(func=cmd_verify_plugin)

    args = parser.parse_args()
    try:
        args.func(args)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(2)


if __name__ == "__main__":
    main()