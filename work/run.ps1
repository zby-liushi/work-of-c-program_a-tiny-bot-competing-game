$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$newHeader = Join-Path $here 'new_api\bot_api.h'

$Profile = -1
$PopArg = 0
$Players = 16
$Maps = 1
$Seed = 1
$Trace = $false
$Replay = $false
$Verbose = $false
$Bots = @()
for ($i = 0; $i -lt $args.Count; $i++) {
    switch ($args[$i]) {
        '-p' { $Profile = [int]$args[++$i] }
        '-m' { $Maps = [int]$args[++$i] }
        '-s' { $Seed = [int]$args[++$i] }
        '-pop' { $PopArg = [int]$args[++$i] }
        '-players' { $Players = [int]$args[++$i] }
        '-trace' { $Trace = $true }
        '-replay' { $Replay = $true }
        '-v' { $Verbose = $true }
        default { $Bots += $args[$i] }
    }
}

if ($Bots.Count -eq 0) {
    $Bots = @(
        (Join-Path $here 'bot_deepseek_v6.c'),
        (Join-Path $here 'bot_kimi_v1.c'),
        (Join-Path $here 'new_api\starter_bot.c')
    )
}

function ResolveBotPath([string]$p) {
    if ([IO.Path]::IsPathRooted($p)) { return (Resolve-Path -LiteralPath $p).Path }
    $a = Join-Path $here $p
    if (Test-Path -LiteralPath $a) { return (Resolve-Path -LiteralPath $a).Path }
    return (Resolve-Path -LiteralPath $p).Path
}

function ShowNativeError([string]$text, [int]$code, [string]$what) {
    Write-Output ("=== {0} FAILED (exit {1}) ===" -f $what, $code)
    $lines = $text -split "`r?`n" | Where-Object { $_.Trim() -ne '' }
    $key = @($lines | Where-Object { $_ -match 'error|undefined|multiple definition|first defined|ld returned|cannot open|No such' })
    if ($key.Count -eq 0) { $key = @($lines | Select-Object -First 20) }
    if ($key.Count -eq 0) { Write-Output '  (gcc produced no output - the target file may be locked by a running process)' }
    $key | ForEach-Object { Write-Output ('  ' + $_.Trim()) }
    if ($text -match 'multiple definition') {
        Write-Output '  HINT: two bots define the same non-static function. Make helpers "static" in the bot .c.'
    }
}

# ---------- filter out files that are not bots (e.g. worker.c has main / no execute_strategy) ----------
$valid = @()
foreach ($b in $Bots) {
    $p = $null
    try { $p = ResolveBotPath $b } catch { Write-Output ("SKIP: {0}  (file not found)" -f $b); continue }
    $name = [IO.Path]::GetFileName($p)
    $txt = ''
    try { $txt = [IO.File]::ReadAllText($p, [Text.Encoding]::UTF8) } catch { }
    if ($txt -match '(?m)^\s*(int|void)\s+main\s*\(') {
        Write-Output ("SKIP: {0}  (has main(): it is a program, not a bot)" -f $name)
        continue
    }
    if ($txt -notmatch 'execute_strategy') {
        Write-Output ("SKIP: {0}  (no execute_strategy)" -f $name)
        continue
    }
    $valid += $p
}
if ($valid.Count -eq 0) { throw 'no valid bot files (all skipped)' }
if ($valid.Count -lt $Bots.Count) {
    Write-Output ("-- kept {0} of {1} files as bots --" -f $valid.Count, $Bots.Count)
}
$Bots = $valid
if ($Players -lt 2 -or $Players -gt 16) { throw 'seat count must be between 2 and 16' }
if ($Bots.Count -gt 16 -or ($PopArg -eq 0 -and $Bots.Count -gt $Players)) {
    throw 'more bots selected than available seats'
}

$build = Join-Path $here 'arena_build'
Remove-Item $build -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $build | Out-Null
Copy-Item $newHeader (Join-Path $build 'bot_api.h') -Force

# ---------- compile one object per selected bot ----------
$names = @()
$objs = @()
for ($k = 0; $k -lt $Bots.Count; $k++) {
    $src = $Bots[$k]
    $base = [IO.Path]::GetFileNameWithoutExtension($src)
    $names += $base
    $copy = Join-Path $build ('bot_' + $k + '.c')
    Copy-Item $src $copy -Force
    $obj = Join-Path $build ('b' + $k + '.o')
    $objs += $obj
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $out = (& gcc -std=c11 -O2 -Wall -Wextra -Werror ("-Dexecute_strategy=b{0}_execute" -f $k) ("-Dcleanup_memory=b{0}_cleanup" -f $k) -c $copy -o $obj 2>&1 | Out-String)
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    if ($code -ne 0) {
        ShowNativeError $out $code ("compile seat $k ($base)")
        throw 'bot compile failed'
    }
}

# ---------- bots.h ----------
$NB = $Bots.Count

$lines = @('#ifndef BOTS_H', '#define BOTS_H', '#include "bot_api.h"')
for ($k = 0; $k -lt $NB; $k++) {
    $lines += "Action b${k}_execute(const WorldState*, void**);"
    $lines += "void b${k}_cleanup(void*);"
}
$lines += "#define NB $NB"
$nameStr = ($names | ForEach-Object { '"' + $_ + '"' }) -join ', '
$lines += "static const char* BOT_NAMES[NB] = { $nameStr };"
$fnStr = (0..($NB - 1) | ForEach-Object { "b${_}_execute" }) -join ', '
$clStr = (0..($NB - 1) | ForEach-Object { "b${_}_cleanup" }) -join ', '
$lines += "static Action (*STRATS[NB])(const WorldState*, void**) = { $fnStr };"
$lines += "static void (*CLEANS[NB])(void*) = { $clStr };"
$lines += '#endif'
Set-Content -Encoding ascii (Join-Path $build 'bots.h') ($lines -join "`n")

# ---------- link ----------
Copy-Item (Join-Path $here 'arena.c') (Join-Path $build 'arena.c') -Force
# unique exe name: a still-running previous arena.exe must never block the link
$arenaExe = Join-Path $build ('arena_' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.exe')
$linkArgs = @('-std=c11', '-O2', '-Wall', '-Wextra') + @((Join-Path $build 'arena.c')) + $objs + @('-o', $arenaExe)
$old = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$out = (& gcc @linkArgs 2>&1 | Out-String)
$code = $LASTEXITCODE
$ErrorActionPreference = $old
if ($code -ne 0) {
    ShowNativeError $out $code 'arena link'
    throw 'arena link failed'
}

# ---------- run ----------
if ($Replay) { $Trace = $true }

$runArgs = @('-p', "$Profile", '-m', "$Maps", '-s', "$Seed", '-pop', "$PopArg", '-players', "$Players")
if ($Verbose) { $runArgs += '-v' }
if ($Trace) { $runArgs += @('-trace', (Join-Path $here 'game.trace')) }
& $arenaExe @runArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# build self-contained replay and open it in browser (no python needed)
if ($Replay) {
    $traceFile = Join-Path $here 'game.trace'
    $tplFile = Join-Path $here 'view.html'
    $outFile = Join-Path $here 'replay.html'
    if (Test-Path $traceFile) {
        $tpl = [IO.File]::ReadAllText($tplFile, [Text.Encoding]::UTF8)
        $bytes = [IO.File]::ReadAllBytes($traceFile)
        $b64 = [Convert]::ToBase64String($bytes)
        $outHtml = $tpl.Replace('__TRACE_B64__', $b64)
        [IO.File]::WriteAllText($outFile, $outHtml, (New-Object Text.UTF8Encoding($false)))
        Write-Output "replay.html generated: $outFile"
        Start-Process $outFile
    } else {
        Write-Output "warning: $traceFile not found"
    }
}
