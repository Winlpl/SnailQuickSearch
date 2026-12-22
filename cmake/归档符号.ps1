# 把一份发版构建的 PDB 与对应 exe/dll 复制到私有符号目录（不进安装包）。
# 用法（仓库根执行）：
#   pwsh -File SnailQuickSearch\cmake\归档符号.ps1 [-Version 2026.12.22.18]
# 产出：输出\符号\v<版本>\，含 snailqt.exe / xunjieso.dll / 插件可执行与 DLL 及各自 PDB。
param(
    [string]$Version = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$build = Join-Path $repo 'SnailQuickSearch\build\windows-x64'
$outWin = Join-Path $repo '输出\Windows'
if (-not $Version) {
    $hdr = Join-Path $build 'generated\xjs_build_version.h'
    if (Test-Path -LiteralPath $hdr) {
        $m = [regex]::Match((Get-Content -LiteralPath $hdr -Raw), 'XJS_APP_VERSION "([0-9.]+)"')
        if ($m.Success) { $Version = $m.Groups[1].Value }
    }
}
if (-not $Version) { throw '无法确定版本号：请传 -Version 或先构建生成 xjs_build_version.h' }
$dest = Join-Path $repo "输出\符号\v$Version"
New-Item -ItemType Directory -Force -Path $dest | Out-Null

# 1) 收集 PDB：优先私有符号区（CMake CMAKE_PDB_OUTPUT_DIRECTORY_RELEASE），
#    兼容旧布局（构建目录 / 插件子目录），按文件名去重。
$pdbSources = @()
foreach ($dir in @(
    (Join-Path $build 'symbols\Release'),
    (Join-Path $build 'Release'),
    (Join-Path $build 'Release\plugins')
)) {
    if (Test-Path -LiteralPath $dir) {
        $pdbSources += Get-ChildItem -LiteralPath $dir -Recurse -Filter '*.pdb' -File -ErrorAction SilentlyContinue
    }
}
foreach ($pat in @('plugins\*\Release\*.pdb', 'plugins\*\*.pdb')) {
    $pdbSources += Get-ChildItem -Path (Join-Path $build $pat) -File -ErrorAction SilentlyContinue
}
$pdbs = @{}
foreach ($f in $pdbSources) {
    if ($f.Name -match '^vc\d+\.pdb$') { continue }
    if (-not $pdbs.ContainsKey($f.Name)) { $pdbs[$f.Name] = $f }
}
if (-not $pdbs.ContainsKey('snailqt.pdb')) {
    throw "找不到 snailqt.pdb（构建目录：$build）；请用 Release 配置构建宿主（CMake 已开启 Release /Zi + /DEBUG）"
}
foreach ($f in $pdbs.Values) { Copy-Item -LiteralPath $f.FullName -Destination $dest -Force }

# 2) 对应二进制：llvm-symbolizer 需要带调试引用的 exe/dll + 同目录 PDB 才能还原行号
$bins = @()
$exe = Join-Path $outWin 'snailqt.exe'
if (Test-Path -LiteralPath $exe) { $bins += $exe }
$eng = Join-Path $outWin 'xunjieso.dll'
if (Test-Path -LiteralPath $eng) { $bins += $eng }
foreach ($pat in @('plugins\*\*.dll', 'plugins\*\*.exe')) {
    Get-ChildItem -Path (Join-Path $outWin $pat) -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notmatch '^Qt6' } | ForEach-Object { $bins += $_.FullName }
}
foreach ($b in $bins) { Copy-Item -LiteralPath $b -Destination $dest -Force }

$files = Get-ChildItem -LiteralPath $dest -File | Sort-Object Name
$info = @(
    "蜗牛快搜私有符号归档（禁止随安装包发布）"
    "版本: $Version"
    "构建目录: $build"
    "文件数: $($files.Count)"
    ""
) + ($files | ForEach-Object { "{0}  {1}  {2}" -f $_.Name, $_.Length, $_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss') })
[IO.File]::WriteAllLines((Join-Path $dest '符号说明.txt'), $info, [Text.UTF8Encoding]::new($false))
Write-Output "已归档 $($files.Count) 个文件到 $dest"