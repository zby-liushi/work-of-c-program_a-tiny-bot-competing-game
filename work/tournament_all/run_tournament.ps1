# run_tournament.ps1 -- 32-bot official-rule tournament driver
#   - compile every bot with the official command (-Werror)
#   - protocol smoke test (2 states, checks stdout purity / crash)
#   - link all bots into arena.exe and run 15 maps x seat rotation
#   - write results/leaderboard.csv and results/report.txt
param(
    [int]$Maps = 15,
    [int]$Seed = 20261207,
    [switch]$All,
    [switch]$SkipProtocol,
    [switch]$KeepGoing
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$work = Split-Path -Parent $here
$api  = Join-Path $work 'new_api'
$build = Join-Path $here '_build'
$field = Join-Path $here 'field'
$res  = Join-Path $here 'results'
New-Item -ItemType Directory -Force $build, $field, $res | Out-Null

function Sanitize([string]$s) {
    $s = [IO.Path]::GetFileNameWithoutExtension($s)
    return ($s -replace '[^A-Za-z0-9_.-]', '_')
}

# name -> source path (default headline field of 32)
$defaultField = @(
    @{ n='bot_v6';                 p="$work\bots\bot.c" },
    @{ n='bot_deepseek2';          p="$work\bots\bot.deepseek2.c" },
    @{ n='bot_deepseek_v14';       p="$work\bots\bot_deepseek_v14.c" },
    @{ n='bot_good1';              p="$work\bots\bot_good1.c" },
    @{ n='bot_gpt';                p="$work\bots\bot_gpt.c" },
    @{ n='bot_hunyuan_A1';         p="$work\bots\bot_hunyuan_A1.c" },
    @{ n='bot_hunyuan_A2';         p="$work\bots\bot_hunyuan_A2.c" },
    @{ n='bot_hunyuan_A3';         p="$work\bots\bot_hunyuan_A3.c" },
    @{ n='bot_hunyuan_A4';         p="$work\bots\bot_hunyuan_A4.c" },
    @{ n='bot_hunyuan_v9';         p="$work\bots\bot_hunyuan_v9.c" },
    @{ n='bot_hybrid';             p="$work\bots\bot_hybrid.c" },
    @{ n='bot_qw1';                p="$work\bots\bot_qw1.c" },
    @{ n='bot_qw2';                p="$work\bots\bot_qw2.c" },
    @{ n='bot_qw3';                p="$work\bots\bot_qw3.c" },
    @{ n='bot_qw4';                p="$work\bots\bot_qw4.c" },
    @{ n='bot_v11';                p="$work\bots\bot_v11.c" },
    @{ n='bot1qwfinal';            p="$work\bots\bot1qwfinal.c" },
    @{ n='bot4';                   p="$work\bots\bot4.c" },
    @{ n='botdeepseek3';           p="$work\bots\botdeepseek3.c" },
    @{ n='botyuanshi';             p="$work\bots\botyuanshi.c" },
    @{ n='botzanshizuiqiang';      p="$work\bots\botzanshizuiqiang.c" },
    @{ n='kimi_v1';                p="$work\bot_kimi_v1.c" },
    @{ n='official_hybrid';        p="D:\official test\hybird\bot.c" },
    @{ n='official_deepseek86';    p="D:\official test\official test qizhong botdeepseek 86.62\bot.c" },
    @{ n='bot_deepseek_v13';       p="$work\bot_deepseek_v13.c" },
    @{ n='bot_deepseek_v12';       p="$work\bot_deepseek_v12.c" },
    @{ n='bot_deepseek_v11';       p="$work\bot_deepseek_v11.c" },
    @{ n='bot_deepseek_v10';       p="$work\bot_deepseek_v10.c" },
    @{ n='bot_deepseek_v9';        p="$work\bot_deepseek_v9.c" },
    @{ n='bot_deepseek_v8';        p="$work\bot_deepseek_v8.c" },
    @{ n='bot_deepseek_v7';        p="$work\bot_deepseek_v7.c" },
    @{ n='starter';                p="$work\new_api\starter_bot.c" }
)

if ($All) {
    $roots = @("$work", "$work\bots", "D:\official test", "D:\qizhongyouxi\new",
               "D:\qizhongyouxi\程序设计期中作业_学生包\程序设计期中作业_学生包。已改\自测\variants")
    $seen = @{}
    $list = New-Object System.Collections.ArrayList
    foreach ($r in $roots) {
        if (-not (Test-Path $r)) { continue }
        foreach ($f in (Get-ChildItem -Recurse -File -Filter *.c $r -ErrorAction SilentlyContinue)) {
            if ($f.FullName -match '\\arena_build\\|\\build\\|\\new_api\\|\\tournament[^\\]*\\|\\field\\|\\代码\\') { continue }
            $t = [IO.File]::ReadAllText($f.FullName)
            if ($t -notmatch 'execute_strategy') { continue }
            if ($t -match '(?m)^\s*int\s+main\s*\(') { continue }
            $h = (Get-FileHash $f.FullName -Algorithm SHA256).Hash
            if ($seen.ContainsKey($h)) { continue }
            $seen[$h] = 1
            [void]$list.Add(@{ n=(Sanitize $f.Name); p=$f.FullName })
        }
    }
    $defaultField = $list.ToArray()
}

# ---------- compile + protocol check, build field in order ----------
$ok = New-Object System.Collections.ArrayList
$failed = New-Object System.Collections.ArrayList
$ti = 0
foreach ($b in $defaultField) {
    $ti++
    if (-not (Test-Path $b.p)) { Write-Host ("SKIP {0}: missing {1}" -f $b.n, $b.p); continue }
    $stamp = "{0:d2}" -f $ti
    $copy = Join-Path $field ("$stamp" + "_" + $b.n + ".c")
    Copy-Item $b.p $copy -Force
    $wexe = Join-Path $build ("w$ti.exe")
    $log = & gcc -std=c11 -O2 -Wall -Wextra -Werror -I $api $copy (Join-Path $api 'worker.c') -o $wexe 2>&1
    if ($LASTEXITCODE -ne 0) {
        $failed += [pscustomobject]@{ name=$b.n; stage='compile'; log=($log -join "`n") }
        Write-Host ("FAIL compile  {0}" -f $b.n)
        if (-not $KeepGoing) { }
        continue
    }
    if (-not $SkipProtocol) {
        $empty = ('0 0 ' * 225).TrimEnd()
        $resource = ('0 0 ' * 112) + '0 20 ' + ('0 0 ' * 112)
        $msg = [uint32]0x21FF0C0A
        $text = "STATE 1 0 30 30 100 12345 0 $empty`n" +
                "STATE 2 0 30 30 98 12345 1 $resource 1 1 0 2 $msg`nEND`n"
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $wexe
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $p = [System.Diagnostics.Process]::Start($psi)
        try {
            $p.StandardInput.Write($text)
            $p.StandardInput.Close()
            $out = $p.StandardOutput.ReadToEnd()
            $err = $p.StandardError.ReadToEnd()
            if (-not $p.WaitForExit(5000)) { $p.Kill(); throw 'timeout' }
        } catch {
            try { $p.Kill() } catch { }
            $failed += [pscustomobject]@{ name=$b.n; stage='protocol'; log=$_.Exception.Message }
            Write-Host ("FAIL protocol {0}: {1}" -f $b.n, $_.Exception.Message)
            continue
        }
        $lines = @($out -split "`r?`n" | Where-Object { $_.Trim() -ne '' })
        $good = ($lines.Count -eq 2)
        foreach ($ln in $lines) {
            if ($ln -notmatch '^[0-4] [0-3] -?\d+ \d+$') { $good = $false }
        }
        if (-not $good) {
            $failed += [pscustomobject]@{ name=$b.n; stage='protocol'; log=("stdout=" + ($out -replace "`n", '\n')) }
            Write-Host ("FAIL protocol {0}: stdout={1}" -f $b.n, ($out -replace "`n", '\n'))
            continue
        }
    }
    $obj = Join-Path $build ("b$($ok.Count).o")
    $bi = $ok.Count
    $log2 = & gcc -std=c11 -O2 -I $api ("-Dexecute_strategy=b${bi}_execute") ("-Dcleanup_memory=b${bi}_cleanup") -c $copy -o $obj 2>&1
    if ($LASTEXITCODE -ne 0) {
        $failed += [pscustomobject]@{ name=$b.n; stage='object'; log=($log2 -join "`n") }
        Write-Host ("FAIL object   {0}" -f $b.n)
        continue
    }
    [void]$ok.Add([pscustomobject]@{ ti=$ti; name=$b.n; copy=$copy; obj=$obj })
    Write-Host ("ok  {0}" -f $b.n)
}

if ($ok.Count -lt 2) { throw "not enough usable bots ($($ok.Count))" }
if ($ok.Count -gt 128) { throw "too many bots for engine: $($ok.Count)" }

# ---------- bots.h ----------
$n = $ok.Count
$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('#ifndef BOTS_H')
[void]$sb.AppendLine('#define BOTS_H')
[void]$sb.AppendLine('#include "bot_api.h"')
for ($i = 0; $i -lt $n; $i++) {
    [void]$sb.AppendLine("Action b$($i)_execute(const WorldState*, void**);")
    [void]$sb.AppendLine("void b$($i)_cleanup(void*);")
}
[void]$sb.AppendLine("#define NB $n")
$names = ($ok | ForEach-Object { '"' + $_.name.Replace('"','') + '"' }) -join ', '
[void]$sb.AppendLine("static const char* BOT_NAMES[NB] = { $names };")
$fns = (0..($n-1) | ForEach-Object { "b${_}_execute" }) -join ', '
$cls = (0..($n-1) | ForEach-Object { "b${_}_cleanup" }) -join ', '
[void]$sb.AppendLine("static Action (*STRATS[NB])(const WorldState*, void**) = { $fns };")
[void]$sb.AppendLine("static void (*CLEANS[NB])(void*) = { $cls };")
[void]$sb.AppendLine('#endif')
[IO.File]::WriteAllText((Join-Path $build 'bots.h'), $sb.ToString(), (New-Object Text.UTF8Encoding($false)))

# ---------- link ----------
$exe = Join-Path $build 'arena.exe'
$objs = @($ok | ForEach-Object { $_.obj })
$link = & gcc -std=c11 -O2 -Wall -Wextra -I $api -I $build (Join-Path $here 'arena.c') @objs -o $exe -lm 2>&1
if ($LASTEXITCODE -ne 0) {
    Write-Host ($link -join "`n")
    throw 'arena link failed'
}
Write-Host ("linked {0} bots -> {1}" -f $n, $exe)

# ---------- run ----------
$t0 = Get-Date
$outFile = Join-Path $res 'arena_out.txt'
$errFile = Join-Path $res 'arena_err.txt'
$runArgs = @('-m', "$Maps", '-p', '-1', '-s', "$Seed", '-players', '16')
$p = Start-Process -FilePath $exe -ArgumentList $runArgs -RedirectStandardOutput $outFile -RedirectStandardError $errFile -NoNewWindow -PassThru
$p.WaitForExit()
$dt = (Get-Date) - $t0
"elapsed_sec={0:N1}" -f $dt.TotalSeconds | Add-Content $outFile

# ---------- parse ----------
$rows = @()
foreach ($ln in (Get-Content $outFile)) {
    if ($ln -match '^RESULT "(.+)" final=([\d.]+) ab=([\d.]+) li=([\d.]+) ex=([\d.]+) avgA=([\d.]+) avgS=([\d.]+) games=(\d+) dq=(\d+)') {
        $rows += [pscustomobject]@{
            bot=$Matches[1]; final=[double]$Matches[2]; abundant=[double]$Matches[3];
            limited=[double]$Matches[4]; exhaustible=[double]$Matches[5];
            avgA=[double]$Matches[6]; avgS=[double]$Matches[7]; games=[int]$Matches[8]; dq=[int]$Matches[9]
        }
    }
}
$rows | Sort-Object -Property @{Expression='final';Descending=$true} | Export-Csv -Path (Join-Path $res 'leaderboard.csv') -NoTypeInformation -Encoding UTF8
Copy-Item $outFile (Join-Path $res 'report.txt') -Force

# ---------- summary ----------
Write-Host ''
Write-Host '================ FINAL ================'
$ranked = @($rows | Sort-Object -Property @{Expression='final';Descending=$true})
for ($i = 0; $i -lt [Math]::Min(50, $ranked.Count); $i++) {
    $r = $ranked[$i]
    Write-Host ("{0,3}  {1,-26} {2,7:N2}  ab={3,6:N2} li={4,6:N2} ex={5,6:N2}  games={6} dq={7}" -f `
        ($i+1), $r.bot, $r.final, $r.abundant, $r.limited, $r.exhaustible, $r.games, $r.dq)
}
Write-Host ("failed bots: {0}" -f $failed.Count)
Write-Host ("result: {0}" -f (Join-Path $res 'leaderboard.csv'))
