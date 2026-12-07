# run_multi.ps1 -- run the already-linked arena.exe over several independent
# 15-map seed sets, then average (official 15-map sets are private; averaging
# several local sets reduces "which 15 maps" luck).
param(
    [string]$Seeds = "20261207,20261208,20261209",
    [int]$Maps = 15
)
$SeedList = @([regex]::Split($Seeds.Trim(), '[,\s]+') | Where-Object { $_ -ne '' } | ForEach-Object { [int]$_ })
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$res = Join-Path $here 'results'
$exe = Join-Path $here '_build\arena.exe'
if (-not (Test-Path $exe)) { throw "missing $exe; run run_tournament.ps1 first" }

$perRun = @{}
foreach ($seed in $SeedList) {
    $outFile = Join-Path $res ("run_$seed.txt")
    Write-Host ("running seed {0} ..." -f $seed)
    $t0 = Get-Date
    $p = Start-Process -FilePath $exe -ArgumentList @('-m', "$Maps", '-p', '-1', '-s', "$seed", '-players', '16') `
        -RedirectStandardOutput $outFile -RedirectStandardError (Join-Path $res ("err_$seed.txt")) -NoNewWindow -PassThru
    $p.WaitForExit()
    Write-Host ("  done in {0:N1}s" -f ((Get-Date) - $t0).TotalSeconds)
    $rows = @{}
    foreach ($ln in (Get-Content $outFile)) {
        if ($ln -match '^RESULT "(.+)" final=([\d.]+) ab=([\d.]+) li=([\d.]+) ex=([\d.]+) avgA=([\d.]+) avgS=([\d.]+) games=(\d+) dq=(\d+)') {
            $rows[$Matches[1]] = [pscustomobject]@{
                bot=$Matches[1]; final=[double]$Matches[2]; abundant=[double]$Matches[3];
                limited=[double]$Matches[4]; exhaustible=[double]$Matches[5];
                avgA=[double]$Matches[6]; avgS=[double]$Matches[7]; games=[int]$Matches[8]; dq=[int]$Matches[9]
            }
        }
    }
    $perRun[$seed] = $rows
}

# aggregate
$names = @($perRun[$SeedList[0]].Keys)
$agg = @()
foreach ($n in $names) {
    $fs = @(); $ab = @(); $li = @(); $ex = @(); $aa = @(); $as = @(); $dq = 0
    foreach ($s in $SeedList) {
        $r = $perRun[$s][$n]
        if ($null -eq $r) { continue }
        $fs += $r.final; $ab += $r.abundant; $li += $r.limited; $ex += $r.exhaustible
        $aa += $r.avgA; $as += $r.avgS; $dq += $r.dq
    }
    if ($fs.Count -eq 0) { continue }
    $mean = ($fs | Measure-Object -Average).Average
    $sd = 0.0
    if ($fs.Count -gt 1) {
        $sd = [Math]::Sqrt((($fs | ForEach-Object { ($_ - $mean) * ($_ - $mean) } | Measure-Object -Sum).Sum) / ($fs.Count - 1))
    }
    $agg += [pscustomobject]@{
        bot=$n; final=[Math]::Round($mean,2); sd=[Math]::Round($sd,2)
        abundant=[Math]::Round((($ab | Measure-Object -Average).Average),2)
        limited=[Math]::Round((($li | Measure-Object -Average).Average),2)
        exhaustible=[Math]::Round((($ex | Measure-Object -Average).Average),2)
        avgA=[Math]::Round((($aa | Measure-Object -Average).Average),0)
        avgS=[Math]::Round((($as | Measure-Object -Average).Average),1)
        games=($SeedList.Count * $Maps * 16)
        dq=$dq
        runs=($fs -join '/')
    }
}
$agg = @($agg | Sort-Object -Property @{Expression='final';Descending=$true})
$agg | Export-Csv -Path (Join-Path $res 'leaderboard_multi.csv') -NoTypeInformation -Encoding UTF8

Write-Host ''
Write-Host ("================ FINAL over {0} x {1} maps ================" -f $SeedList.Count, $Maps)
for ($i = 0; $i -lt $agg.Count; $i++) {
    $r = $agg[$i]
    Write-Host ("{0,3}  {1,-26} {2,7:N2}  sd={3,5:N2}  ab={4,6:N2} li={5,6:N2} ex={6,6:N2}  runs={7}" -f `
        ($i+1), $r.bot, $r.final, $r.sd, $r.abundant, $r.limited, $r.exhaustible, $r.runs)
}
Write-Host ("csv: {0}" -f (Join-Path $res 'leaderboard_multi.csv'))
