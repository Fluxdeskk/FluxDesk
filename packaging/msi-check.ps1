# Installs a FluxDesk installer for real, starts it, upgrades it, sets it up and removes it again.
# For a computer that is thrown away afterwards, such as a build machine:
#   packaging/msi-check.ps1 -Msi FluxDesk-Lite-win64.msi -Again again\FluxDesk-Lite-win64.msi -Newer newer\FluxDesk-Lite-win64.msi
# -Again is the same version from another build, -Newer a later version.
param([Parameter(Mandatory)][string]$Msi,[string]$Again,[string]$Newer)
$ErrorActionPreference='Stop'
if ($env:GITHUB_ACTIONS -ne 'true') { throw 'This changes the whole computer, so it only runs on a build machine.' }
$title=if ((Split-Path $Msi -Leaf) -like '*-Lite-*') {'FluxDesk Lite'} else {'FluxDesk'}
$folder=Join-Path $env:ProgramFiles $title
$program=Join-Path $folder 'FluxDesk.exe'
$run='HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run'
function Check([bool]$Ok,[string]$What) { if (!$Ok) { throw "Failed: $What" };Write-Output "ok: $What" }
function Install([string[]]$Arguments,[switch]$Fails) {
    $log=Join-Path $env:RUNNER_TEMP 'msi.log'
    $done=Start-Process msiexec.exe -ArgumentList ($Arguments+@('/qn','/norestart','/l*v',"`"$log`"")) -Wait -PassThru
    if ($Fails) { Check ($done.ExitCode -ne 0) "msiexec $Arguments refuses";return }
    if ($done.ExitCode) { Get-Content $log -Tail 120 | Out-Host; throw "msiexec $Arguments ended with $($done.ExitCode)" }
}
function Installed { (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -eq $title).DisplayVersion }
function Ask([string[]]$Arguments) {
    # Its output is redirected, so PowerShell waits for it.
    $text=& $program @Arguments | Out-String
    [PSCustomObject]@{Code=$LASTEXITCODE;Text=$text}
}
$Msi=(Resolve-Path $Msi).Path
$text='{"format":1,"settings":{"mbps":45,"checkForUpdates":false},"password":"nine lives of a cat","unattended":true}'
# From where everyone can change it, the file must not count, and nothing may stay behind.
$loose=Join-Path $env:SystemDrive 'FluxDesk loose'
New-Item -ItemType Directory -Force $loose | Out-Null
icacls $loose /grant '*S-1-5-32-545:(OI)(CI)M' /Q | Out-Null
$text | Set-Content (Join-Path $loose 'setup.json') -Encoding ascii
Install '/i',"`"$Msi`"","SETUPFILE=`"$loose\setup.json`"" -Fails
Check (!(Test-Path $program)) 'a setup file that others can change installs nothing'
Check (!(Get-Service FluxDeskHost -ErrorAction SilentlyContinue)) 'and leaves no service'
$safe=Join-Path $env:ProgramFiles 'FluxDesk check'
New-Item -ItemType Directory -Force $safe | Out-Null
$setup=Join-Path $safe 'setup.json'
$text | Set-Content $setup -Encoding ascii
icacls $safe /setowner '*S-1-5-32-544' /T /Q | Out-Null
Install '/i',"`"$Msi`"",'DESKTOPICON=1','OPENATSIGNIN=1',"SETUPFILE=`"$setup`""
Check (Test-Path $program) 'the program is in Program Files'
Check ((Ask '--version').Text -match "^$title \d+\.\d+\.\d+") 'it starts'
Check ((Start-Process $program -ArgumentList '--check-runtime' -Wait -PassThru).ExitCode -eq 0) 'it has all that it needs'
$status=(Ask '--status').Text | ConvertFrom-Json
Check ($status.installation -eq 'installer') 'it knows that an installer looks after it'
Check ($status.beforeSignIn.on -and $status.beforeSignIn.belongsTo -eq 'this computer') 'access before sign-in belongs to the computer'
Check ((Get-ItemProperty $run).$title -eq "`"$program`" --background --for-everyone") 'it opens for everyone at sign-in'
Check (Test-Path "$env:PUBLIC\Desktop\$title.lnk") 'the icon is on the desktop'
Check ((Get-ItemProperty 'HKLM:\SOFTWARE\Classes\flux\shell\open\command').'(default)' -like "*$program*") 'it opens links'
# Anyone may ask for a repair, so a setup file counts for nothing then.
'{"format":1,"unattended":false}' | Set-Content (Join-Path $safe 'off.json') -Encoding ascii
Install '/fa',"`"$Msi`"","SETUPFILE=`"$safe\off.json`""
Check (((Ask '--status').Text | ConvertFrom-Json).beforeSignIn.on) 'a repair takes no setup file'
if ($Again) {
    $before=Installed
    $files=@(Get-ChildItem $folder -Recurse -File).Count
    Install '/i',"`"$((Resolve-Path $Again).Path)`""
    Check (@(Installed).Count -eq 1 -and (Installed) -eq $before) 'the same version from another build takes the place of the first'
    Check (@(Get-ChildItem $folder -Recurse -File).Count -eq $files) 'with all its files'
    Check ((Start-Process $program -ArgumentList '--check-runtime' -Wait -PassThru).ExitCode -eq 0) 'and it still has all that it needs'
    Check (((Ask '--status').Text | ConvertFrom-Json).beforeSignIn.on) 'and keeps access before sign-in'
    $Msi=(Resolve-Path $Again).Path
}
if ($Newer) {
    $before=Installed
    $open=Start-Process $program -ArgumentList '--background' -PassThru
    Start-Sleep 8
    Check (!$open.HasExited) 'it stays open'
    Install '/i',"`"$((Resolve-Path $Newer).Path)`""
    Check ($open.WaitForExit(5000)) 'the upgrade ended the version before'
    Check (@(Installed).Count -eq 1 -and (Installed) -ne $before) 'only the new version is installed'
    Check (Test-Path "$env:PUBLIC\Desktop\$title.lnk") 'the upgrade kept the icon'
    Check ([bool](Get-ItemProperty $run).$title) 'the upgrade kept opening at sign-in'
    $status=(Ask '--status').Text | ConvertFrom-Json
    Check ($status.beforeSignIn.on) 'the upgrade kept access before sign-in'
    Check ($status.beforeSignIn.sameVersion) 'and brought its service up to date'
    # Whether it opens again takes a session with a desktop, which a build machine may not have.
    Write-Output "open again: $(@(Get-Process FluxDesk -ErrorAction SilentlyContinue).Count) process(es)"
    $Msi=(Resolve-Path $Newer).Path
}
Install '/x',"`"$Msi`""
Check (!(Test-Path $folder)) 'the folder is gone'
Check (!(Get-Service FluxDeskHost -ErrorAction SilentlyContinue)) 'the service is gone'
Check (!(Test-Path (Join-Path $env:ProgramFiles 'FluxDesk Service'))) 'the folder of the service is gone'
Check (!(Get-ItemProperty $run).$title) 'nothing opens at sign-in'
Check (!(Test-Path 'HKLM:\SOFTWARE\FluxDesk\Unattended')) 'the keys of the service are gone'
Check (!(Test-Path "$env:PUBLIC\Desktop\$title.lnk")) 'the icon is gone'
