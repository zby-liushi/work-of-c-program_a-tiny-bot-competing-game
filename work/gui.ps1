$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$runPs1 = Join-Path $here 'run.ps1'
$botsDir = Join-Path $here 'bots'

$form = New-Object System.Windows.Forms.Form
$form.Text = 'PvP Arena - pick bots and run'
$form.ClientSize = New-Object System.Drawing.Size(900, 640)
$form.StartPosition = [System.Windows.Forms.FormStartPosition]::CenterScreen
$form.Font = New-Object System.Drawing.Font('Segoe UI', 9)

$lbl1 = New-Object System.Windows.Forms.Label
$lbl1.Text = 'Bots in this match  (fill seats 0..15 in order; cycles automatically if fewer than 16):'
$lbl1.SetBounds(12, 10, 620, 18)
$form.Controls.Add($lbl1)

$lst = New-Object System.Windows.Forms.ListBox
$lst.SetBounds(12, 32, 560, 300)
$lst.SelectionMode = [System.Windows.Forms.SelectionMode]::MultiExtended
$lst.HorizontalScrollbar = $true
$form.Controls.Add($lst)

$btnAdd = New-Object System.Windows.Forms.Button
$btnAdd.Text = 'Add bots...'
$btnAdd.SetBounds(12, 340, 110, 30)
$form.Controls.Add($btnAdd)

$btnRemove = New-Object System.Windows.Forms.Button
$btnRemove.Text = 'Remove'
$btnRemove.SetBounds(128, 340, 90, 30)
$form.Controls.Add($btnRemove)

$btnClear = New-Object System.Windows.Forms.Button
$btnClear.Text = 'Clear'
$btnClear.SetBounds(224, 340, 80, 30)
$form.Controls.Add($btnClear)

$btnDefault = New-Object System.Windows.Forms.Button
$btnDefault.Text = 'Default 3'
$btnDefault.SetBounds(310, 340, 90, 30)
$form.Controls.Add($btnDefault)

$btnFolder = New-Object System.Windows.Forms.Button
$btnFolder.Text = 'Open bots folder'
$btnFolder.SetBounds(406, 340, 120, 30)
$form.Controls.Add($btnFolder)

$lblP = New-Object System.Windows.Forms.Label
$lblP.Text = 'Environment'
$lblP.SetBounds(600, 12, 280, 18)
$form.Controls.Add($lblP)
$cmbP = New-Object System.Windows.Forms.ComboBox
$cmbP.SetBounds(600, 32, 200, 24)
$cmbP.DropDownStyle = [System.Windows.Forms.ComboBoxStyle]::DropDownList
foreach ($x in 'All three', 'Abundant', 'Limited', 'Exhaustible') { [void]$cmbP.Items.Add($x) }
$cmbP.SelectedIndex = 0
$form.Controls.Add($cmbP)

$lblM = New-Object System.Windows.Forms.Label
$lblM.Text = 'Maps'
$lblM.SetBounds(600, 70, 60, 18)
$form.Controls.Add($lblM)
$txtM = New-Object System.Windows.Forms.TextBox
$txtM.SetBounds(600, 90, 60, 24)
$txtM.Text = '3'
$form.Controls.Add($txtM)

$lblS = New-Object System.Windows.Forms.Label
$lblS.Text = 'Seed'
$lblS.SetBounds(680, 70, 60, 18)
$form.Controls.Add($lblS)
$txtS = New-Object System.Windows.Forms.TextBox
$txtS.SetBounds(680, 90, 80, 24)
$txtS.Text = '1'
$form.Controls.Add($txtS)

$chkR = New-Object System.Windows.Forms.CheckBox
$chkR.Text = 'Generate replay + open browser'
$chkR.SetBounds(600, 126, 300, 24)
$chkR.Checked = $true
$form.Controls.Add($chkR)

$chkV = New-Object System.Windows.Forms.CheckBox
$chkV.Text = 'Verbose (one line per game)'
$chkV.SetBounds(600, 154, 300, 24)
$form.Controls.Add($chkV)

$btnRun = New-Object System.Windows.Forms.Button
$btnRun.Text = 'RUN'
$btnRun.SetBounds(600, 190, 190, 46)
$btnRun.Font = New-Object System.Drawing.Font('Segoe UI', 13, [System.Drawing.FontStyle]::Bold)
$form.Controls.Add($btnRun)

$lblStat = New-Object System.Windows.Forms.Label
$lblStat.Text = 'Ready.'
$lblStat.SetBounds(600, 244, 300, 20)
$form.Controls.Add($lblStat)

$lbl3 = New-Object System.Windows.Forms.Label
$lbl3.Text = 'Output'
$lbl3.SetBounds(12, 384, 200, 18)
$form.Controls.Add($lbl3)

$txtOut = New-Object System.Windows.Forms.TextBox
$txtOut.SetBounds(12, 404, 876, 224)
$txtOut.Multiline = $true
$txtOut.ScrollBars = [System.Windows.Forms.ScrollBars]::Both
$txtOut.ReadOnly = $true
$txtOut.WordWrap = $false
$txtOut.Font = New-Object System.Drawing.Font('Consolas', 9)
$form.Controls.Add($txtOut)

# ---------------- handlers ----------------
$btnAdd.Add_Click({
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Filter = 'C source (*.c)|*.c|All files (*.*)|*.*'
    $dlg.Multiselect = $true
    if (Test-Path $botsDir) { $dlg.InitialDirectory = $botsDir }
    if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
        foreach ($f in $dlg.FileNames) { [void]$lst.Items.Add($f) }
    }
})

$btnRemove.Add_Click({
    for ($i = $lst.SelectedIndices.Count - 1; $i -ge 0; $i--) {
        $lst.Items.RemoveAt($lst.SelectedIndices[$i])
    }
})

$btnClear.Add_Click({ $lst.Items.Clear() })

$btnDefault.Add_Click({
    $lst.Items.Clear()
    $cands = @(
        (Join-Path $here 'bot_v2.c'),
        (Join-Path $here 'bot_kimi.c'),
        (Join-Path $here 'new_api\starter_bot.c')
    )
    foreach ($c in $cands) { [void]$lst.Items.Add($c) }
})

$btnFolder.Add_Click({
    if (Test-Path $botsDir) { Start-Process explorer.exe $botsDir }
    else { [void][System.Windows.Forms.MessageBox]::Show("Folder not found: $botsDir") }
})

$script:job = $null
$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 400
$timer.Add_Tick({
    if ($script:job -ne $null -and $script:job.State -ne 'Running') {
        $out = ''
        try { $out = (Receive-Job -Job $script:job -ErrorAction SilentlyContinue) -join "`r`n" } catch { }
        if (-not $out) { $out = '(no output)' }
        $txtOut.Text = $out + "`r`n`r`n[state] " + $script:job.State
        $lblStat.Text = 'Done. state=' + $script:job.State
        $btnRun.Enabled = $true
        Remove-Job -Job $script:job -Force -ErrorAction SilentlyContinue
        $script:job = $null
        $timer.Stop()
    }
})

$btnRun.Add_Click({
    if ($lst.Items.Count -eq 0) {
        [void][System.Windows.Forms.MessageBox]::Show('Please add at least one bot .c file first.')
        return
    }
    $bots = @()
    foreach ($it in $lst.Items) { $bots += [string]$it }
    $prof = -1
    switch ($cmbP.SelectedIndex) {
        0 { $prof = -1 }
        1 { $prof = 0 }
        2 { $prof = 1 }
        3 { $prof = 2 }
    }
    $maps = 3
    [void][int]::TryParse($txtM.Text, [ref]$maps)
    $seed = 1
    [void][int]::TryParse($txtS.Text, [ref]$seed)
    $replay = $chkR.Checked
    $verbose = $chkV.Checked

    $btnRun.Enabled = $false
    $lblStat.Text = 'Running... (compiling 16 seats)'
    $txtOut.Text = ''
    $script:job = Start-Job -ArgumentList $runPs1, $bots, $prof, $maps, $seed, $replay, $verbose -ScriptBlock {
        param($runPs1, $bots, $prof, $maps, $seed, $replay, $verbose)
        Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force
        $a = @('-p', "$prof", '-m', "$maps", '-s', "$seed")
        if ($verbose) { $a += '-v' }
        if ($replay) { $a += '-replay' }
        $a += $bots
        & $runPs1 @a *>&1 | Out-String
    }
    $timer.Start()
})

[void]$form.ShowDialog()
