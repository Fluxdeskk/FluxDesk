# Make the Windows installer from the portable package that windows.ps1 left in dist.
# Needs Inno Setup 6.6 or newer (https://jrsoftware.org/isinfo.php).
param([switch]$Lite,[string]$Compiler)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. "$PSScriptRoot\windows-target.ps1"
$target=Get-FluxWindowsTarget $Lite.IsPresent
$build=Join-Path $root $target.Build
$program=Get-Item -LiteralPath "$build\$($target.Program).exe"
$version=$program.VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') {throw 'Build FluxDesk first.'}
$release=Join-Path "$root\dist\$version" $target.Directory
$app=(Resolve-Path -LiteralPath "$release\$($target.Name)").Path
Test-FluxWindowsBinaries $app $target.Architecture
if ((Get-FileHash "$app\$($target.Program).exe").Hash -ne (Get-FileHash $program.FullName).Hash) {
    throw 'Regenerate the portable package before the installer.'
}
if (-not $Compiler) {
    $places=@()
    foreach ($folder in ${env:ProgramFiles(x86)},$env:ProgramFiles,"$env:LOCALAPPDATA\Programs") {
        foreach ($major in 7,6) {$places+="$folder\Inno Setup $major\ISCC.exe"}
    }
    # On the path there may be only a shortcut, without the translations beside it.
    $places+=@(Get-Command ISCC.exe -ErrorAction SilentlyContinue | ForEach-Object Source)
    $Compiler=$places | Where-Object {(Test-Path -LiteralPath $_) -and (Test-Path -LiteralPath (Join-Path (Split-Path $_) 'Default.isl'))} | Select-Object -First 1
    if (-not $Compiler) {throw 'Install Inno Setup, or name its ISCC.exe with -Compiler.'}
}
# The names that the app and the MSIX package use, also in a branded build (packaging/brand.py).
$id='FluxDesk.Desktop';$name='FluxDesk';$publisher='TLK Industries';$company='FluxDesk'
$icon="$PSScriptRoot\FluxDesk.ico"
$branded=Test-Path -LiteralPath "$build\brand\msix.json"
if ($branded) {
    $named=[IO.File]::ReadAllText("$build\brand\msix.json",[Text.Encoding]::UTF8) | ConvertFrom-Json
    $id=[string]$named.name;$name=[string]$named.displayName;$publisher=[string]$named.publisherName
    if ($id -cnotmatch '^[A-Za-z0-9][A-Za-z0-9.-]{1,44}[A-Za-z0-9]\z') {throw 'Invalid package name in brand\msix.json.'}
    $company=$program.VersionInfo.CompanyName
    $icon="$build\brand\icons\AppIcon.ico" # A renamed client may not carry the FluxDesk logo.
}
if ($Lite) {$id+='.Lite';$name+=' Lite'}
foreach ($text in $name,$publisher,$company) {
    if (-not $text -or $text -match "[\\/:*?`"<>|{}'\r\n]") {throw "The installer can't use the name $text."}
}
$extra=Join-Path $build 'setup'
New-Item -ItemType Directory -Force -Path $extra | Out-Null
function Write-Part([string]$File,[string[]]$Lines) {
    [IO.File]::WriteAllLines("$extra\$File",$Lines,[Text.UTF8Encoding]::new($true))
}
$file="$($target.Name)-Setup-$($target.Suffix)"
$values=[ordered]@{Source=$app;Out=$extra;File=$file;Id=$id;Name=$name;Program=$target.Program;Publisher=$publisher;
                   Company=$company;Version=$version;Arch=$target.Architecture}
if (Test-Path -LiteralPath $icon) {$values.Icon=$icon}
if (-not $branded) {$values.Url='https://fluxdeskk.github.io/'}
Write-Part 'values.iss' @($values.GetEnumerator() | ForEach-Object {'#define My{0} "{1}"' -f $_.Key,$_.Value})
# A language needs Inno Setup's own translation, and older versions have fewer.
$texts=[IO.File]::ReadAllText("$PSScriptRoot\setup-texts.json",[Text.Encoding]::UTF8) | ConvertFrom-Json
$languages=@();$messages=@()
foreach ($language in $texts.PSObject.Properties | Where-Object Name -ne 'about') {
    $source=$language.Value.File
    if (-not (Test-Path -LiteralPath (Join-Path (Split-Path $Compiler) $source.Substring(9)))) {
        Write-Output "This Inno Setup has no $source"
        continue
    }
    $languages+='Name: "{0}"; MessagesFile: "{1}"' -f $language.Name,$source
    foreach ($text in $language.Value.PSObject.Properties | Where-Object Name -ne 'File') {
        $messages+='{0}.{1}={2}' -f $language.Name,$text.Name,$text.Value.Replace('%NAME%',$name)
    }
}
Write-Part 'languages.iss' $languages
Write-Part 'texts.iss' $messages
Write-Part 'folders.iss' @(Get-ChildItem -LiteralPath $app -Directory | ForEach-Object {'Type: filesandordirs; Name: "{{app}}\{0}"' -f $_.Name})
& $Compiler /Qp "/DExtra=$extra" "$PSScriptRoot\setup.iss"
if ($LASTEXITCODE) {throw 'Inno Setup could not make the installer.'}
$made="$extra\$file.exe"
if ($env:FLUX_SIGN_COMMAND) {
    $sign=$env:FLUX_SIGN_COMMAND -split ';'
    & $sign[0] @($sign | Select-Object -Skip 1) $made
    if ($LASTEXITCODE) {throw 'Could not sign the installer.'}
}
Move-Item -LiteralPath $made -Destination "$release\$file.exe" -Force
Get-FileHash -Algorithm SHA256 -LiteralPath "$release\$file.exe"
