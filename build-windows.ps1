param(
    [string]$Config = 'Release',
    [int]$Parallel = 8
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $root 'build\windows-x64'
$outExe = $null
$cacheFile = Join-Path $buildDir 'CMakeCache.txt'
if (Test-Path -LiteralPath $cacheFile) {
    $m = Select-String -LiteralPath $cacheFile -Pattern '^XJS_OUTPUT_DIR:PATH=(.+)$' -Encoding UTF8 | Select-Object -First 1
    if ($m) { $outExe = Join-Path $m.Matches[0].Groups[1].Value.Trim() 'snailqt.exe' }
}

# 链接前先结束正在运行的 snailqt：输出目录的 exe 被占用时 MSBuild 会报 LNK1104。
# 普通权限结束不掉（管理员令牌启动的实例）时，脚本自己走一次 UAC 的 taskkill，不要求调用方手工杀进程。
function Stop-RunningSnailqt {
    $procs = @(Get-Process -Name snailqt -ErrorAction SilentlyContinue)
    if ($procs.Count -eq 0) { return }

    foreach ($p in $procs) {
        try {
            Stop-Process -Id $p.Id -Force -ErrorAction Stop
        } catch {
            $taskkill = Join-Path $env:SystemRoot 'System32\taskkill.exe'
            $null = Start-Process -FilePath $taskkill `
                -ArgumentList @('/PID', "$($p.Id)", '/F') `
                -Verb RunAs -Wait -PassThru
        }
    }

    Start-Sleep -Milliseconds 600
    $left = @(Get-Process -Name snailqt -ErrorAction SilentlyContinue)
    if ($left.Count -gt 0) {
        throw "snailqt 仍在运行（PID: $($left.Id -join ', ')），请检查是否有更高权限的实例。"
    }
    Write-Host '已结束占用输出目录的 snailqt 进程。'
}

Stop-RunningSnailqt

Write-Host "构建 $Config ..."
& cmake --build $buildDir --config $Config --target snailqt --parallel $Parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($outExe -and (Test-Path -LiteralPath $outExe)) {
    $item = Get-Item -LiteralPath $outExe
    Write-Host ("产物: {0} ({1:N0} 字节, {2:yyyy-MM-dd HH:mm:ss})" -f $item.FullName, $item.Length, $item.LastWriteTime)
}
exit 0
