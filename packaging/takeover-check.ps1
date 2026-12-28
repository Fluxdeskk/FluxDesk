# takeover-check.ps1 -New FluxDesk-win64.zip -Old a.zip,b.zip: takeover-check.sh for Windows.
param([Parameter(Mandatory)][string]$New,[Parameter(Mandatory)][string[]]$Old,[string]$Pictures='pictures')
$ErrorActionPreference='Stop'
if ($env:GITHUB_ACTIONS -ne 'true') {throw 'This ends FluxDesk, so it only runs on a build machine.'}
Add-Type -AssemblyName System.Windows.Forms,System.Drawing
New-Item -ItemType Directory -Force $Pictures | Out-Null
function Shot([string]$name) {
    $area=[System.Windows.Forms.SystemInformation]::VirtualScreen
    $image=New-Object System.Drawing.Bitmap $area.Width,$area.Height
    $draw=[System.Drawing.Graphics]::FromImage($image)
    try {$draw.CopyFromScreen($area.Left,$area.Top,0,0,$image.Size);$image.Save((Join-Path (Resolve-Path $Pictures) "$name.png"))}
    catch {"No picture of the desktop: $_"} finally {$draw.Dispose();$image.Dispose()}
}
function Unpack([string]$zip,[string]$name) {
    $folder=Join-Path $env:RUNNER_TEMP $name
    Expand-Archive $zip $folder
    (Get-ChildItem $folder -Recurse -Filter FluxDesk.exe | Select-Object -First 1).FullName
}
function Running([string]$exe) {@(Get-Process FluxDesk -ErrorAction SilentlyContinue | Where-Object Path -eq $exe)}
$app=Unpack $New 'takeover-new'
$number=0
foreach ($zip in $Old) {
    $number++
    $earlier=Unpack $zip "takeover-old$number"
    Start-Process $earlier -ArgumentList '--background'
    Start-Sleep 12
    "$(Split-Path $zip -Leaf): $((Get-Item $earlier).VersionInfo.ProductVersion) runs in $(@(Running $earlier).Count) process(es)"
    if (@(Running $earlier).Count -ne 1) {throw 'The earlier version does not run'}
    Start-Process $app
    for ($i=0;$i -lt 40 -and @(Running $earlier).Count;$i++) {Start-Sleep 1}
    "After $i s the earlier one runs in $(@(Running $earlier).Count) process(es)"
    Start-Sleep 6;Shot "takeover-$number"
    "The new one runs in $(@(Running $app).Count) process(es)"
    Get-ChildItem "$env:LOCALAPPDATA\FluxDesk*" -Recurse -Filter *.log -ErrorAction SilentlyContinue | Select-String 'takes its place|does not end' | Select-Object -Last 2 | ForEach-Object Line
    if (@(Running $earlier).Count -or @(Running $app).Count -ne 1) {throw 'The earlier version keeps the new one from starting'}
    Running $app | Stop-Process -Force
    Start-Sleep 3
}
'The new version takes over.'
