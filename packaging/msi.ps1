# Builds the Windows installer from the folder that windows.ps1 made, with WiX 5:
#   dotnet tool install --global wix --version 5.0.2
# FLUX_SIGN_COMMAND signs it, as in packaging/details.cmake. The programs inside keep the
# signatures they were built with, as FluxDesk.exe only starts helpers it knows by their hash.
# -As and -Out make one that says another version, only to try an upgrade with packaging/msi-check.ps1.
param([switch]$Lite,[string]$Wix='wix',[string]$As,[string]$Out)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot 'windows-target.ps1')
$target=Get-FluxWindowsTarget $Lite.IsPresent
$build=Join-Path $root $target.Build
$version=(Get-Item -LiteralPath "$build\$($target.Program).exe").VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Build FluxDesk first.' }
$release=Join-Path "$root\dist\$version" $target.Directory
$app=(Resolve-Path -LiteralPath "$release\$($target.Name)").Path
if ((Get-FileHash "$app\$($target.Program).exe").Hash -ne (Get-FileHash "$build\$($target.Program).exe").Hash) {
    throw 'Regenerate the portable package before the installer.'
}
Test-FluxWindowsBinaries $app $target.Architecture
$title=$target.Program
# The same product for Windows as long as these stay. Full and Lite can be installed side by side.
$code=if ($Lite) {'7C0F6D52-0D3B-4A2C-9E0E-5C5E0B6F4D21'} else {'E2A7B8B4-61B5-4B43-8E9C-3D1F2E6A7C10'}
$icon=Join-Path $PSScriptRoot 'FluxDesk.ico'
$maker='TLK Industries'
$website='https://fluxdeskk.github.io'
$brand=Join-Path $build 'brand'
if (Test-Path -LiteralPath "$brand\program") {
    # A branded build needs an upgrade code of its own, the same for each of its versions.
    $sum=[Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes("installer $title $Lite"))
    $code=[guid]::new([byte[]]$sum[0..15]).ToString()
    $icon="$brand\icons\AppIcon.ico"
    if (!(Test-Path -LiteralPath $icon)) { throw 'Add an icon to the brand file. An installer needs one.' }
    $website='https://github.com'
}
if ($Lite) { $title+=' Lite' }
$name="$($target.Name)-$($target.Suffix).msi"
if ($As) { $version=$As }
if ($Out) { New-Item -ItemType Directory -Force $Out | Out-Null }
$msi=Join-Path $(if ($Out) {(Resolve-Path $Out).Path} else {$release}) $name
$work=Join-Path $build 'msi'
$found=(& $Wix --version) -join ''
if ($LASTEXITCODE -or $found -notmatch '^5\.') { throw "This needs WiX 5, found '$found'. Run: dotnet tool install --global wix --version 5.0.2" }
& $Wix build "$PSScriptRoot\windows.wxs" -arch $target.Architecture -o $msi -pdbtype none -intermediateFolder $work `
    -d "Title=$title" -d "Program=$($target.Program)" -d "Version=$version" -d "UpgradeCode=$code" -d "Source=$app" -d "Icon=$icon" -d "Maker=$maker" -d "Website=$website"
if ($LASTEXITCODE) { throw 'WiX could not build the installer.' }
if ($env:FLUX_SIGN_COMMAND) {
    $sign=$env:FLUX_SIGN_COMMAND -split ';'
    & $sign[0] @($sign | Select-Object -Skip 1) $msi
    if ($LASTEXITCODE) { throw "Could not sign $name" }
}
# Unpack it without installing and compare every file, so that nothing is missing or changed.
$open=Join-Path $work 'unpacked'
if (Test-Path -LiteralPath $open) { Remove-Item -LiteralPath $open -Recurse -Force }
$done=Start-Process msiexec.exe -ArgumentList '/a',"`"$msi`"",'/qn',"TARGETDIR=`"$open`"" -Wait -PassThru
if ($done.ExitCode) { throw "Windows can't open the installer ($($done.ExitCode))." }
$there=@(Get-ChildItem -LiteralPath $open -Recurse -File | Where-Object {$_.Name -ne $name})
$wanted=@(Get-ChildItem -LiteralPath $app -Recurse -File)
$inside=(Get-ChildItem -LiteralPath $open -Recurse -Filter "$($target.Program).exe" | Select-Object -First 1).DirectoryName
if ($there.Count -ne $wanted.Count) { throw "The installer has $($there.Count) files instead of $($wanted.Count)." }
foreach ($file in $wanted) {
    $copy=Join-Path $inside $file.FullName.Substring($app.Length+1)
    if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { throw "$copy differs." }
}
Remove-Item -LiteralPath $open -Recurse -Force
Get-FileHash -Algorithm SHA256 $msi
