param([string]$Port='COM6',[switch]$CheckOnly)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
function Test-Number([string]$Text,[uint32]$Min,[uint32]$Max) {
    [uint32]$n=0
    if($Text -cmatch '^0x[0-9a-fA-F]+$') {
        $ok=[uint32]::TryParse($Text.Substring(2),[Globalization.NumberStyles]::AllowHexSpecifier,[Globalization.CultureInfo]::InvariantCulture,[ref]$n)
    } elseif($Text -cmatch '^(0|[1-9][0-9]*)$') {
        $ok=[uint32]::TryParse($Text,[ref]$n)
    } else { return $false }
    return $ok -and $n -ge $Min -and $n -le $Max
}
function Test-SensorAddress([string]$Text) {
    if(-not(Test-Number $Text 8 119)){return $false}
    $n=if($Text.StartsWith('0x')){[Convert]::ToUInt32($Text.Substring(2),16)}else{[Convert]::ToUInt32($Text,10)}
    return $n -notin @(32,81,112,113)
}
function Test-Command([string]$Text) {
    if($Text.Contains("`r") -or $Text.Contains("`n")){return $false}
    $parts=@($Text -split '[ \t]+' | Where-Object {$_ -ne ''})
    if($parts.Count -eq 1){return $parts[0] -cin @('help','scan','muxscan','pitot','watch','stop','status','io','clear')}
    if($parts.Count -eq 2){
        if($parts[0] -ceq 'pitot'){return Test-SensorAddress $parts[1]}
        if($parts[0] -ceq 'period'){return Test-Number $parts[1] 10 5000}
        if($parts[0] -ceq 'speed'){return $parts[1] -cin @('100','400')}
    }
    if($parts.Count -eq 3 -and $parts[0] -ceq 'read'){
        return (Test-Number $parts[1] 8 119) -and (Test-Number $parts[2] 1 16)
    }
    if($parts.Count -eq 4 -and $parts[0] -ceq 'tap'){
        return (Test-Number $parts[1] 112 113) -and (Test-Number $parts[2] 0 7) -and (Test-SensorAddress $parts[3])
    }
    return $false
}
if($CheckOnly){
    foreach($c in @('scan','muxscan','pitot','pitot 0x28','watch','stop','status','io','clear','help','period 10','period 5000','speed 100','speed 400','read 0x28 4','tap 0x70 0 0x29','tap 0x71 7 0x28')){
        if(-not(Test-Command $c)){throw "Geweigerd: $c"}
    }
    foreach($c in @('start','reset','mode control','hz 40','speed 200','period 9','period 5001','read 0x28 17','tap 0x72 0 0x29','tap 0x70 8 0x29','tap 0x70 0 0x20','pitot 0x51',"scan`nwatch")){
        if(Test-Command $c){throw "Onterecht toegestaan: $c"}
    }
    'PASS I2C-commandos en grenswaarden; geen motorcommandos'
}
[Windows.Forms.Application]::EnableVisualStyles()
$form=New-Object Windows.Forms.Form
$form.Text='Waveshare I2C - monitor met apart invoerveld'
$form.Size=New-Object Drawing.Size(1060,730)
$form.MinimumSize=New-Object Drawing.Size(850,600)
$form.StartPosition='CenterScreen'
$top=New-Object Windows.Forms.FlowLayoutPanel
$top.Dock='Top';$top.Height=42;$top.Padding=New-Object Windows.Forms.Padding(5)
$portBox=New-Object Windows.Forms.TextBox
$portBox.Text=$Port;$portBox.Width=90
$connect=New-Object Windows.Forms.Button
$connect.Text='Verbinden';$connect.Width=110
$state=New-Object Windows.Forms.Label
$state.Text='Niet verbonden. Sluit eerst de oude monitor.';$state.AutoSize=$true;$state.Padding=New-Object Windows.Forms.Padding(8)
$top.Controls.AddRange(@($portBox,$connect,$state))
$bottom=New-Object Windows.Forms.Panel
$bottom.Dock='Bottom';$bottom.Height=115
$hint=New-Object Windows.Forms.Label
$hint.Text='Typ hieronder scan, pitot of watch en druk Enter of Verzenden. Logregels blijven hierboven.'
$hint.SetBounds(10,5,990,22);$hint.Anchor='Top,Left,Right'
$entry=New-Object Windows.Forms.TextBox
$entry.SetBounds(10,30,820,28);$entry.Anchor='Top,Left,Right';$entry.Font=New-Object Drawing.Font('Consolas',12)
$send=New-Object Windows.Forms.Button
$send.Text='Verzenden';$send.SetBounds(840,29,100,29);$send.Anchor='Top,Right'
$notice=New-Object Windows.Forms.Label
$notice.Text='Begin met scan. Daarna pitot en watch. Stop uitlezen met stop. Deze test bestuurt geen motor.'
$notice.SetBounds(10,66,1000,40);$notice.Anchor='Top,Left,Right'
$bottom.Controls.AddRange(@($hint,$entry,$send,$notice))
$view=New-Object Windows.Forms.TextBox
$view.Multiline=$true;$view.ReadOnly=$true;$view.ScrollBars='Both';$view.WordWrap=$false;$view.Dock='Fill'
$view.Font=New-Object Drawing.Font('Consolas',10)
$form.Controls.Add($view);$form.Controls.Add($bottom);$form.Controls.Add($top)
if($CheckOnly){$form.Dispose();'PASS venster en invoerveld aangemaakt; geen poort geopend';return}
$script:serial=$null;$script:writer=$null;$script:pending=''
$logDir=Join-Path $PSScriptRoot 'logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$logPath=Join-Path $logDir ('gui-monitor-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'.log')
$script:writer=New-Object IO.StreamWriter($logPath,$true,[Text.Encoding]::UTF8)
$script:writer.AutoFlush=$true
function Show-Text([string]$Text) {
    $script:writer.Write($Text)
    if($view.TextLength -gt 100000){$view.Text=$view.Text.Substring($view.TextLength-50000)}
    $view.AppendText($Text)
}
function Close-Port {
    if($script:serial){try{$script:serial.Close()}catch{};$script:serial.Dispose();$script:serial=$null}
    $connect.Text='Verbinden';$portBox.Enabled=$true
}
function Send-Command {
    $command=$entry.Text.Trim()
    if(-not(Test-Command $command)){$notice.Text='Ongeldig. Gebruik scan, pitot, watch, stop, status, help, muxscan, tap, read, period of speed 100/400.';return}
    if(-not $script:serial -or -not $script:serial.IsOpen){$notice.Text='Eerst Verbinden kiezen.';return}
    try{
        $script:serial.Write($command+"`n")
        Show-Text ("`r`n[VERZONDEN] "+$command+"`r`n")
        $notice.Text='Verzonden: '+$command+'. Controleer de log voor het antwoord van de I2C-test.'
        $entry.Clear();$entry.Focus()
    }catch{Show-Text ("`r`n[FOUT] "+$_.Exception.Message+"`r`n");Close-Port;$state.Text='Verbinding verloren';$notice.Text='Verbinding verbroken; automatisch uitlezen op het bord kan doorgaan. Er wordt niets opnieuw verstuurd.'}
}
$connect.Add_Click({
    if($script:serial -and $script:serial.IsOpen){Close-Port;$state.Text='Verbinding gesloten; watch op het bord kan doorgaan';return}
    try{
        $script:serial=New-Object IO.Ports.SerialPort($portBox.Text.Trim(),115200,[IO.Ports.Parity]::None,8,[IO.Ports.StopBits]::One)
        $script:serial.DtrEnable=$false;$script:serial.RtsEnable=$false;$script:serial.Handshake=[IO.Ports.Handshake]::None
        $script:serial.ReadTimeout=50;$script:serial.WriteTimeout=500;$script:serial.Encoding=[Text.Encoding]::ASCII
        $script:serial.Open();$script:pending='';$connect.Text='Verbreken';$portBox.Enabled=$false
        $state.Text='Verbonden met '+$script:serial.PortName+' - wachten op I2C-status'
        Show-Text ("`r`n[VERBONDEN] "+$script:serial.PortName+" 115200 baud. Log: "+$logPath+"`r`n")
        $entry.Focus()
    }catch{Close-Port;$state.Text='Verbinden mislukt';$notice.Text=$_.Exception.Message;Show-Text ("`r`n[FOUT] "+$_.Exception.Message+"`r`n")}
})
$send.Add_Click({Send-Command})
$entry.Add_KeyDown({if($_.KeyCode -eq [Windows.Forms.Keys]::Enter){$_.SuppressKeyPress=$true;Send-Command}})
$timer=New-Object Windows.Forms.Timer
$timer.Interval=100
$timer.Add_Tick({
    if(-not $script:serial -or -not $script:serial.IsOpen){return}
    try{
        $chunk=$script:serial.ReadExisting()
        if($chunk){
            Show-Text $chunk
            $script:pending+=$chunk
            while(($end=$script:pending.IndexOf("`n")) -ge 0){
                $line=$script:pending.Substring(0,$end).TrimEnd("`r")
                $script:pending=$script:pending.Substring($end+1)
                if($line.StartsWith('STATUS ')){$state.Text=$line}
            }
            if($script:pending.Length -gt 8192){$script:pending=''}
        }
    }catch{Show-Text ("`r`n[FOUT] "+$_.Exception.Message+"`r`n");Close-Port;$state.Text='Leesfout; verbinding gesloten'}
})
$form.Add_FormClosing({$timer.Stop();Close-Port;if($script:writer){$script:writer.Dispose()}})
$timer.Start()
try{[void]$form.ShowDialog()}finally{$timer.Dispose();$form.Dispose()}
