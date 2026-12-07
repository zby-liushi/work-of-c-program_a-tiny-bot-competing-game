param([string]$Seeds = "1,2")
Write-Host ("raw=[{0}]" -f $Seeds)
$Seeds = @([regex]::Split($Seeds.Trim(), '[,\s]+') | Where-Object { $_ -ne '' } | ForEach-Object { [int]$_ })
Write-Host ("count={0} values={1}" -f $Seeds.Count, ($Seeds -join '|'))
foreach($s in $Seeds){ Write-Host "seed $s" }
