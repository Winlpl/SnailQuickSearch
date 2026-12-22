# 把一份崩溃报告里的 `#NN 模块+0x偏移` 用私有符号目录还原成源码行号。
# 用法：
#   pwsh -File SnailQuickSearch\cmake\还原崩溃栈.ps1 -Report <崩溃报告.txt> [-SymbolsDir 输出\符号\v<版本>]
# 输出：与报告同目录的 <报告名>.还原.txt（UTF-8），并回显摘要。
param(
    [Parameter(Mandatory = $true)][string]$Report,
    [string]$SymbolsDir = '',
    [string]$LlvmSymbolizer = 'C:\Program Files\LLVM\bin\llvm-symbolizer.exe'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $SymbolsDir) {
    $ver = ''
    $lines = [IO.File]::ReadAllLines($Report, [Text.Encoding]::UTF8)
    foreach ($l in $lines) {
        if ($l -match '^\s*软件版本:\s*(\S+)') { $ver = $Matches[1]; break }
    }
    if ($ver) { $SymbolsDir = Join-Path $repo "输出\符号\v$ver" }
}
if (-not $SymbolsDir -or -not (Test-Path -LiteralPath $SymbolsDir)) {
    throw "找不到符号目录：$SymbolsDir（先运行 归档符号.ps1，或传 -SymbolsDir）"
}
if (-not (Test-Path -LiteralPath $LlvmSymbolizer)) { throw "找不到 llvm-symbolizer：$LlvmSymbolizer" }

# 解码崩溃报告（UTF-16 BOM / UTF-8）
$bytes = [IO.File]::ReadAllBytes($Report)
$text = ''
if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
    $text = [Text.Encoding]::Unicode.GetString($bytes, 2, $bytes.Length - 2)
} elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
    $text = [Text.Encoding]::UTF8.GetString($bytes, 3, $bytes.Length - 3)
} else {
    $text = [Text.Encoding]::UTF8.GetString($bytes)
}
$reportLines = $text -split "`r?`n"
$moduleCache = @{}
$symCache = @{}
function Find-Binary([string]$name) {
    if ($moduleCache.ContainsKey($name)) { return $moduleCache[$name] }
    $hit = Get-ChildItem -LiteralPath $SymbolsDir -Recurse -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -ieq $name } | Select-Object -First 1
    $p = if ($hit) { $hit.FullName } else { '' }
    $moduleCache[$name] = $p
    return $p
}
$out = New-Object System.Collections.Generic.List[string]
$frameRe = [regex]'^\s*#(\d+)\s+(\S+)\+0x([0-9a-fA-F]+)\s*$'
foreach ($l in $reportLines) {
    $m = $frameRe.Match($l)
    if (-not $m.Success) { $out.Add($l); continue }
    $idx = $m.Groups[1].Value
    $mod = $m.Groups[2].Value
    $off = $m.Groups[3].Value
    $bin = Find-Binary $mod
    if (-not $bin) {
        $out.Add("$l    ; 符号目录缺少 $mod")
        continue
    }
    $key = "$bin|$off"
    if (-not $symCache.ContainsKey($key)) {
        $res = & $LlvmSymbolizer --obj=$bin --relative-address --output-style=GNU "0x$off" 2>$null | Select-Object -First 2
        $symCache[$key] = (($res | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join ' @ ')
    }
    $sym = $symCache[$key]
    if (-not $sym) { $sym = '??' }
    $out.Add("$l    => $sym")
}
$outPath = $Report + '.还原.txt'
[IO.File]::WriteAllLines($outPath, $out, [Text.UTF8Encoding]::new($false))
Write-Output "已还原: $outPath"
$out | Where-Object { $_ -match '=>' } | Select-Object -First 12 | ForEach-Object { Write-Output $_ }