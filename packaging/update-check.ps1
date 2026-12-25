# update-check.ps1 -From 1.0.0 -To 1.0.1 -Package FluxDesk-Lite-win64.zip
# The published app of an earlier version updates itself to the newest release, by
# the same clicks as a person. With the same version twice it only looks around.
param([Parameter(Mandatory)][string]$From,[Parameter(Mandatory)][string]$To,[Parameter(Mandatory)][string]$Package,[string]$Pictures='pictures')
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Windows.Forms,System.Drawing
$element=[System.Windows.Automation.AutomationElement]
$scope=[System.Windows.Automation.TreeScope]
New-Item -ItemType Directory -Force $Pictures | Out-Null
function Shot([string]$name) {
    $area=[System.Windows.Forms.SystemInformation]::VirtualScreen
    $image=New-Object System.Drawing.Bitmap $area.Width,$area.Height
    $draw=[System.Drawing.Graphics]::FromImage($image)
    try {$draw.CopyFromScreen($area.Left,$area.Top,0,0,$image.Size);$image.Save((Join-Path (Resolve-Path $Pictures) "$name.png"))}
    catch {"No picture of the desktop: $_"} finally {$draw.Dispose();$image.Dispose()}
}
function Buttons {
    $type=New-Object System.Windows.Automation.PropertyCondition($element::ControlTypeProperty,[System.Windows.Automation.ControlType]::Button)
    foreach ($p in @(Get-Process FluxDesk -ErrorAction SilentlyContinue)) {
        $mine=New-Object System.Windows.Automation.PropertyCondition($element::ProcessIdProperty,$p.Id)
        foreach ($w in $element::RootElement.FindAll($scope::Children,$mine)) {
            foreach ($b in $w.FindAll($scope::Descendants,$type)) {
                try {if (!$b.Current.IsOffscreen) {[pscustomobject]@{Name=$b.Current.Name;Enabled=$b.Current.IsEnabled;Button=$b}}} catch {}
            }
        }
    }
}
function Press([string]$pattern,[int]$seconds) {
    for ($end=(Get-Date).AddSeconds($seconds);(Get-Date) -lt $end;Start-Sleep -Milliseconds 700) {
        $found=Buttons | Where-Object {$_.Name -match $pattern -and $_.Enabled} | Select-Object -First 1
        if ($found) {
            "Pressing `"$($found.Name)`""
            $found.Button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke();return
        }
    }
    Shot 'missing';"There are: "+((Buttons | ForEach-Object Name) -join ' | ')
    throw "No button like $pattern after $seconds s"
}
$folder=Join-Path $env:RUNNER_TEMP ('old-'+[IO.Path]::GetFileNameWithoutExtension($Package))
$zip="$folder.zip"
Invoke-WebRequest -UseBasicParsing "https://github.com/Fluxdeskk/FluxDesk/releases/download/v$From/$Package" -OutFile $zip
Expand-Archive $zip $folder
$exe=(Get-ChildItem $folder -Recurse -Filter FluxDesk.exe | Select-Object -First 1).FullName
$root=Split-Path $exe
$version={(Get-Item $exe).VersionInfo.ProductVersion}
"Version $(& $version) in $root"
if ((& $version) -ne $From) {throw 'Another version than expected'}
Set-Content (Join-Path $root 'my notes.txt') 'mine'
$profileKey='HKCU:\Software\FluxDesk\FluxDesk'+$(if ($Package -match 'Lite') {' Lite'} else {''})
New-Item -Force $profileKey | Out-Null
Set-ItemProperty $profileKey somethingOfMine 'still here'
$first=Start-Process $exe -PassThru
Start-Sleep 14
Shot 'started'
"Buttons: "+((Buttons | ForEach-Object Name) -join ' | ')
# The first start asks this, and an update never restarts the app under a question.
try {Press '^No thanks$' 20} catch {'It asked nothing.'}
Start-Sleep 1;Shot 'answered'
"Buttons: "+((Buttons | ForEach-Object Name) -join ' | ')
if ($From -eq $To) {if ($first.HasExited) {throw 'It ended'};"It runs. There is nothing newer to look for.";Stop-Process $first;return}
Press '^Updates?( available)?$' 60
Start-Sleep 2;Shot 'offered'
Press '^Update now$' 30
$end=(Get-Date).AddSeconds(300)
while ((Get-Date) -lt $end) {
    Start-Sleep 2
    $now=@(Get-Process FluxDesk -ErrorAction SilentlyContinue)
    if ((& $version) -eq $To -and $first.HasExited -and $now.Count -eq 1) {break}
}
Start-Sleep 12;Shot 'updated'
$now=@(Get-Process FluxDesk -ErrorAction SilentlyContinue)
"Version $(& $version), $($now.Count) process(es), the first one $(if ($first.HasExited) {'ended'} else {'still runs'})"
"Notes: $(Get-Content (Join-Path $root 'my notes.txt')), setting: $((Get-ItemProperty $profileKey).somethingOfMine)"
Get-ChildItem $env:LOCALAPPDATA\FluxDesk -Recurse -Filter *.log -ErrorAction SilentlyContinue | ForEach-Object {Copy-Item $_.FullName $Pictures;Select-String -Path $_.FullName -Pattern 'pdate|ersion|started as' | Select-Object -Last 25 | ForEach-Object Line}
if ((& $version) -ne $To -or $now.Count -ne 1 -or !$first.HasExited) {throw "It did not become $To"}
if ((Get-ItemProperty $profileKey).somethingOfMine -ne 'still here' -or !(Test-Path (Join-Path $root 'my notes.txt'))) {throw 'Something of the person is gone'}
"$From updated itself to $To and runs."
Stop-Process $now
