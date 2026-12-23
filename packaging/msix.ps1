param(
    [switch]$Lite,
    [string]$CertificateThumbprint,
    [string]$TimestampUrl,
    [string]$Publisher='CN=FluxDesk Preview',
    [string]$DisplayName='FluxDesk',
    [string]$PublisherName='TLK Industries'
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. "$PSScriptRoot\windows-target.ps1"
$target=Get-FluxWindowsTarget $Lite.IsPresent
$edition=$target.Name
$build=Join-Path $root $target.Build
$identity='FluxDesk.Desktop'
# A branded build (packaging/brand.py) names its own package. Parameters given here still win.
$brand=Join-Path $build 'brand'
$branded=Test-Path -LiteralPath "$brand\msix.json"
if ($branded) {
    $named=[IO.File]::ReadAllText("$brand\msix.json",[Text.Encoding]::UTF8) | ConvertFrom-Json
    $identity=[string]$named.name
    if ($identity -cnotmatch '^[A-Za-z0-9][A-Za-z0-9.-]{1,44}[A-Za-z0-9]\z') {throw 'Invalid package name in brand\msix.json.'}
    if (-not $PSBoundParameters.ContainsKey('Publisher')) {$Publisher=[string]$named.publisher}
    if (-not $PSBoundParameters.ContainsKey('DisplayName')) {$DisplayName=[string]$named.displayName}
    if (-not $PSBoundParameters.ContainsKey('PublisherName')) {$PublisherName=[string]$named.publisherName}
}
if ($Lite) { $identity+='Lite'; $DisplayName+=' Lite' }
$version=(Get-Item -LiteralPath "$build\$($target.Program).exe").VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Build FluxDesk first.' }
$release=Join-Path "$root\dist\$version" $target.Directory
$app=(Resolve-Path -LiteralPath "$release\$edition").Path
Test-FluxWindowsBinaries $app $target.Architecture
if ((Get-FileHash "$app\$($target.Program).exe").Hash -ne (Get-FileHash "$build\$($target.Program).exe").Hash) {
    throw 'Regenerate the portable package before MSIX packaging.'
}
$assets=Join-Path $build 'msix'
New-Item -ItemType Directory -Force -Path $assets | Out-Null
$env:PATH="$env:QT_DIR\bin;$env:PATH"
if ($branded) {
    # FluxIcons draws the FluxDesk logo, which a renamed client may not carry (TRADEMARKS.md).
    foreach($size in 44,50,150) {
        $tile="$brand\icons\Tile$size.png"
        if (-not (Test-Path -LiteralPath $tile)) {throw 'Add an icon to the brand file. An MSIX package needs tiles.'}
        Copy-Item -LiteralPath $tile -Destination $assets -Force
    }
} else {
    cmake --build $build --target FluxIcons
    if ($LASTEXITCODE) {throw 'Build of desktop icon helper failed.'}
    Push-Location $assets
    try {
        & "$build\FluxIcons.exe" --msix
        if ($LASTEXITCODE) {throw 'Tile generation failed.'}
    } finally {Pop-Location}
}
$Publisher=[Security.SecurityElement]::Escape($Publisher)
$DisplayName=[Security.SecurityElement]::Escape($DisplayName)
$PublisherName=[Security.SecurityElement]::Escape($PublisherName)
$manifest=@"
<?xml version="1.0" encoding="utf-8"?>
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
         xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
         xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"
         IgnorableNamespaces="uap rescap">
  <Identity Name="$identity" Publisher="$Publisher" Version="$version.0" ProcessorArchitecture="$($target.Architecture)"/>
  <Properties>
    <DisplayName>$DisplayName</DisplayName>
    <PublisherDisplayName>$PublisherName</PublisherDisplayName>
    <Logo>Assets\Tile50.png</Logo>
  </Properties>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.19041.0" MaxVersionTested="10.0.26100.0"/>
  </Dependencies>
  <Resources><Resource Language="en-us"/></Resources>
  <Applications>
    <Application Id="$($target.Program -replace '-','')" Executable="$($target.Program).exe" EntryPoint="Windows.FullTrustApplication">
      <uap:VisualElements DisplayName="$DisplayName" Description="Remote desktop and team workspaces"
                          BackgroundColor="transparent" Square150x150Logo="Assets\Tile150.png" Square44x44Logo="Assets\Tile44.png"/>
      <Extensions>
        <uap:Extension Category="windows.protocol">
          <uap:Protocol Name="flux"><uap:DisplayName>$DisplayName invitation</uap:DisplayName></uap:Protocol>
        </uap:Extension>
      </Extensions>
    </Application>
  </Applications>
  <Capabilities>
    <rescap:Capability Name="runFullTrust"/>
    <!-- The optional helpers for displays, gamepads and access before sign-in request UAC only after local approval. -->
    <rescap:Capability Name="allowElevation"/>
    <DeviceCapability Name="microphone"/>
    <DeviceCapability Name="webcam"/>
  </Capabilities>
</Package>
"@
[IO.File]::WriteAllText("$assets\AppxManifest.xml",$manifest)
$mapping=@('[Files]',('"{0}\AppxManifest.xml" "AppxManifest.xml"' -f $assets))
foreach($size in 44,50,150) { $mapping+=('"{0}\Tile{1}.png" "Assets\Tile{1}.png"' -f $assets,$size) }
foreach ($file in Get-ChildItem -LiteralPath $app -File -Recurse) {
    $mapping+=('"{0}" "{1}"' -f $file.FullName,$file.FullName.Substring($app.Length+1))
}
Set-Content -LiteralPath "$assets\files.txt" -Value $mapping -Encoding Unicode
makeappx.exe pack /o /f "$assets\files.txt" /p "$release\$edition-unsigned.msix"
if ($LASTEXITCODE) { throw 'MSIX validation or packaging failed.' }
if ($CertificateThumbprint) {
    if ($CertificateThumbprint -notmatch '^[a-fA-F0-9]{40}$') {throw 'Invalid certificate thumbprint.'}
    $signArgs=@('sign','/sha1',$CertificateThumbprint,'/fd','SHA256')
    if ($TimestampUrl) {
        if ($TimestampUrl -notmatch '^https://[^\s]+$') {throw 'Specify an HTTPS timestamp URL.'}
        $signArgs+=@('/tr',$TimestampUrl,'/td','SHA256')
    }
    $signed=Join-Path $assets "$edition-signed.msix"
    Copy-Item -LiteralPath "$release\$edition-unsigned.msix" -Destination $signed -Force
    signtool.exe @signArgs $signed
    if ($LASTEXITCODE) {throw 'MSIX signing failed.'}
    signtool.exe verify /pa $signed
    if ($LASTEXITCODE) {throw 'MSIX verification failed.'}
    Copy-Item -LiteralPath $signed -Destination "$release\$edition.msix" -Force
    Get-FileHash -Algorithm SHA256 -LiteralPath "$release\$edition.msix"
} else {
    Write-Output "Unsigned MSIX built. Sign with a trusted certificate matching the manifest publisher before deployment."
}
