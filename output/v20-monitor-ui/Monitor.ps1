param([string]$Port='COM6',[switch]$CheckOnly)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
function Test-Command([string]$Text) {
    if($Text -cmatch '^(help|status|stop|mode read|mode control|period 40|period 100)$'){return $true}
    if($Text -cmatch '^hz ([0-9]+(?:\.[0-9]+)?)$'){
        $value=[double]::Parse($Matches[1],[Globalization.CultureInfo]::InvariantCulture)
        return $value -ge 0 -and $value -le 50
    }
    return $false
}
if($CheckOnly){
    foreach($c in @('status','mode control','hz 40','stop','period 40')){if(-not(Test-Command $c)){throw "Geweigerd: $c"}}
    foreach($c in @('start','reset','hz 51','hz NaN',"hz 40`nmode control")){if(Test-Command $c){throw "Onterecht toegestaan: $c"}}
    'PASS commandovalidatie'
}
[Windows.Forms.Application]::EnableVisualStyles()
$form=New-Object Windows.Forms.Form
$form.Text='Waveshare V20 - monitor met apart invoerveld'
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
$hint.Text='Typ hieronder een commando en druk Enter of Verzenden. START en RESET blijven fysieke knoppen.'
$hint.SetBounds(10,5,990,22);$hint.Anchor='Top,Left,Right'
$entry=New-Object Windows.Forms.TextBox
$entry.SetBounds(10,30,820,28);$entry.Anchor='Top,Left,Right';$entry.Font=New-Object Drawing.Font('Consolas',12)
$send=New-Object Windows.Forms.Button
$send.Text='Verzenden';$send.SetBounds(840,29,100,29);$send.Anchor='Top,Right'
$notice=New-Object Windows.Forms.Label
$notice.Text='Voorbeeld: mode control, hz 40, status, stop. Sluiten van dit venster stopt de motor NIET.'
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
    if(-not(Test-Command $command)){$notice.Text='Ongeldig. Gebruik help, status, stop, mode read/control, hz 0..50 of period 40/100.';return}
    if(-not $script:serial -or -not $script:serial.IsOpen){$notice.Text='Eerst Verbinden kiezen.';return}
    try{
        $script:serial.Write($command+"`n")
        Show-Text ("`r`n[VERZONDEN] "+$command+"`r`n")
        $notice.Text='Verzonden: '+$command+'. Controleer de STATE-regel voor bevestiging door de firmware.'
        $entry.Clear();$entry.Focus()
    }catch{Show-Text ("`r`n[FOUT] "+$_.Exception.Message+"`r`n");Close-Port;$state.Text='Verbinding verloren';$notice.Text='Gebruik fysieke STOP indien nodig; herstellen verstuurt geen commando opnieuw.'}
}
$connect.Add_Click({
    if($script:serial -and $script:serial.IsOpen){Close-Port;$state.Text='Verbinding gesloten; geen STOP verstuurd';return}
    try{
        $script:serial=New-Object IO.Ports.SerialPort($portBox.Text.Trim(),115200,[IO.Ports.Parity]::None,8,[IO.Ports.StopBits]::One)
        $script:serial.DtrEnable=$false;$script:serial.RtsEnable=$false;$script:serial.Handshake=[IO.Ports.Handshake]::None
        $script:serial.ReadTimeout=50;$script:serial.WriteTimeout=500;$script:serial.Encoding=[Text.Encoding]::ASCII
        $script:serial.Open();$script:pending='';$connect.Text='Verbreken';$portBox.Enabled=$false
        $state.Text='Verbonden met '+$script:serial.PortName+' - nog geen STATE ontvangen'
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
                if($line.StartsWith('STATE=')){$state.Text=$line}
            }
            if($script:pending.Length -gt 8192){$script:pending=''}
        }
    }catch{Show-Text ("`r`n[FOUT] "+$_.Exception.Message+"`r`n");Close-Port;$state.Text='Leesfout; verbinding gesloten'}
})
$form.Add_FormClosing({$timer.Stop();Close-Port;if($script:writer){$script:writer.Dispose()}})
$timer.Start()
try{[void]$form.ShowDialog()}finally{$timer.Dispose();$form.Dispose()}
