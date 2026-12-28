# Install, repeat, update and uninstall with a real installer. It changes this account's
# FluxDesk settings and is meant for a PC that is thrown away, such as GitHub's.
param(
    [Parameter(Mandatory)][string]$Setup,    # The installer
    [Parameter(Mandatory)][string]$Package,  # The folder with the same files
    [string]$Pictures='setup-pictures',
    [switch]$Earlier                         # An app from before 1.0.2, which can't be asked to end
)
$ErrorActionPreference='Stop'
$Setup=(Resolve-Path $Setup).Path;$Package=(Resolve-Path $Package).Path
New-Item -ItemType Directory -Force $Pictures | Out-Null
$Pictures=(Resolve-Path $Pictures).Path
$name=(Get-Item $Setup).VersionInfo.ProductName.Trim()
$tag=[IO.Path]::GetFileNameWithoutExtension($Setup)
$root="$env:LOCALAPPDATA\Programs\$name";$exe="$root\FluxDesk.exe"
$run='HKCU:\Software\Microsoft\Windows\CurrentVersion\Run';$settings="HKCU:\Software\FluxDesk\$name"
$menu="$env:APPDATA\Microsoft\Windows\Start Menu\Programs\$name.lnk"
$script:step=0
function Good([string]$What,[bool]$Holds) {if ($Holds) {"ok    $What"} else {Shot "failed-$What";throw "Failed: $What"}}
function Shot([string]$What) {
    Add-Type -AssemblyName System.Windows.Forms,System.Drawing
    $size=[System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    $image=[System.Drawing.Bitmap]::new($size.Width,$size.Height);$draw=[System.Drawing.Graphics]::FromImage($image)
    try {$draw.CopyFromScreen(0,0,0,0,$image.Size);$image.Save("$Pictures\$tag-$($What -replace '[^A-Za-z0-9-]','-').png")} catch {"No picture: $_"} finally {$draw.Dispose();$image.Dispose()}
}
function Entry {
    Get-ChildItem HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall -ErrorAction SilentlyContinue |
        Get-ItemProperty | Where-Object {$_.PSObject.Properties['InstallLocation'] -and $_.InstallLocation.TrimEnd('\') -eq $root}
}
function Ours {@(Get-Process FluxDesk -ErrorAction SilentlyContinue | Where-Object Path -eq $exe)}
function Until([scriptblock]$What,[int]$Seconds) {
    $end=(Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) {if (& $What) {return $true};Start-Sleep -Milliseconds 300}
    return [bool](& $What)
}
function Install([string[]]$More) {
    $script:step++
    $log="$Pictures\$tag-$script:step.log"
    $p=Start-Process $Setup -ArgumentList (@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/LOG=`"$log`"")+$More) -PassThru
    if (-not $p.WaitForExit(180000)) {Shot 'stuck';Stop-Process $p -Force;throw 'Setup did not end.'}
    $p.ExitCode
}
function Uninstall {
    $script:step++
    Start-Process "$root\unins000.exe" -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/LOG=`"$Pictures\$tag-$script:step.log`"" -Wait
}
"$name from $Setup"
Good 'nothing is installed yet' (-not (Test-Path $root) -and -not (Entry))

# What a person sees first.
$p=Start-Process $Setup -PassThru;Start-Sleep 6;Shot 'wizard'
Get-Process | Where-Object {$_.Name -like "$tag*"} | Stop-Process -Force
Start-Sleep 1

# A folder with somebody's files is refused and stays as it is.
$foreign=Join-Path $env:RUNNER_TEMP "foreign $tag";New-Item -ItemType Directory -Force $foreign | Out-Null;Set-Content "$foreign\letter.txt" 'mine'
Good 'a folder with other files is refused' ((Install "/DIR=`"$foreign`"") -ne 0)
Good 'that folder stays as it was' ((@(Get-ChildItem $foreign -Force).Name -join ',') -eq 'letter.txt')

Good 'it installs' ((Install) -eq 0)
$there=Get-ChildItem $Package -Recurse -File
$wrong=@($there | Where-Object {$other=$root+$_.FullName.Substring($Package.Length);-not (Test-Path $other) -or (Get-FileHash $other).Hash -ne (Get-FileHash $_.FullName).Hash})
Good "all $($there.Count) files are there and the same" ($wrong.Count -eq 0)
Good 'the installed app finds its libraries' ((Start-Process $exe -ArgumentList '--check-runtime' -Wait -PassThru).ExitCode -eq 0)
$version=(Get-Item $exe).VersionInfo.ProductVersion
Good "Windows lists $name $version" ((Entry).DisplayName -eq $name -and (Entry).DisplayVersion -eq $version)
Good 'it is in the Start menu' (Test-Path $menu)
Good 'nothing runs by itself after a first silent installation' ((Ours).Count -eq 0)

# Again, over a running copy, with an update that was cut off and an old version in the list.
New-Item -Force $settings | Out-Null;Set-ItemProperty $settings somethingOfMine 'still here'
$first=Start-Process $exe -PassThru;Start-Sleep 12;Shot 'app'
Good 'the installed app runs' (-not $first.HasExited)
New-Item -ItemType Directory -Force "$root\.fluxdesk-update\moving" | Out-Null
$clock=[Diagnostics.Stopwatch]::StartNew()
Good "it installs over the running app" ((Install) -eq 0)
"      after $([int]$clock.Elapsed.TotalSeconds) s"
Good 'the earlier process ended' $first.HasExited
Good 'the app is back by itself' (Until {(Ours).Count -eq 1} 15)
Good 'the leftovers of an update are gone' (-not (Test-Path "$root\.fluxdesk-update"))
Start-Sleep 8
Good 'it keeps running' ((Ours).Count -eq 1)
if ($Earlier) {
    Ours | Stop-Process -Force
} else {
    # Ending it on request, which the uninstaller relies on.
    Good 'the app ends when asked to' ((Start-Process $exe -ArgumentList '--quit' -Wait -PassThru).ExitCode -eq 0 -and (Ours).Count -eq 0)
    Good 'asking again starts nothing' ((Start-Process $exe -ArgumentList '--quit' -Wait -PassThru).ExitCode -eq 0 -and (Ours).Count -eq 0)
    Set-ItemProperty (Entry).PSPath DisplayVersion '0.0.1'
    Start-Process $exe
    Good 'the app corrects its version in the list' (Until {(Entry).DisplayVersion -eq $version} 30)
    Start-Sleep 6
}
Good 'only one copy runs at most' ((Ours).Count -le 1)

# Files of a later version, an entry of this copy and one of another.
Set-Content "$root\Later.dll" 'x';Set-Content "$root\licenses\Later.txt" 'x';Set-Content "$root\.fluxdesk-files" 'x'
Set-ItemProperty $run $name "`"$exe`" --background"
Set-ItemProperty $settings openAtSignInFor $exe.Replace('\','/')
Set-ItemProperty $run 'Somebody else' "`"$env:TEMP\FluxDesk.exe`" --background"
Uninstall
Good 'the folder is gone' (Until {-not (Test-Path $root)} 30)
Good 'the app ended' ((Ours).Count -eq 0)
Good 'Windows no longer lists it' (-not (Entry))
Good 'the Start menu entry is gone' (-not (Test-Path $menu))
$left=Get-ItemProperty $run
Good 'it no longer opens at sign-in' (-not $left.PSObject.Properties[$name])
Good 'the entry of another program stays' ([bool]$left.PSObject.Properties['Somebody else'])
$kept=Get-ItemProperty $settings
Good 'the settings stay' ($kept.somethingOfMine -eq 'still here' -and -not $kept.PSObject.Properties['openAtSignInFor'])

Good 'it installs again afterwards' ((Install) -eq 0 -and (Test-Path $exe))
# Somebody had the ZIP of an earlier version, and it still runs in the background from Downloads.
if ([version]$version -gt [version]'1.0.2') {
    $zip=($tag -replace '-Setup','')+'.zip';$old="$env:USERPROFILE\Downloads\old $tag"
    Invoke-WebRequest -UseBasicParsing "https://github.com/Fluxdeskk/FluxDesk/releases/download/v1.0.2/$zip" -OutFile "$env:RUNNER_TEMP\$zip"
    Expand-Archive "$env:RUNNER_TEMP\$zip" $old -Force
    $before=Start-Process (Get-ChildItem $old -Recurse -Filter FluxDesk.exe | Select-Object -First 1).FullName -ArgumentList '--background' -PassThru
    Start-Sleep 12
    Good 'the earlier version runs in the background' (-not $before.HasExited)
    Start-Process $exe
    Good 'the installed version takes its place' (Until {$before.HasExited} 40)
    Start-Sleep 6;Shot 'takeover'
    Good 'only the installed version runs' (@(Get-Process FluxDesk).Count -eq 1 -and (Ours).Count -eq 1)
    Good 'the earlier copy left Downloads' (Until {-not (Get-ChildItem $old)} 60)
}
Uninstall
Good 'and goes again' (Until {-not (Test-Path $root)} 30)
Remove-ItemProperty $run 'Somebody else'
"The installer of $name $version works."
