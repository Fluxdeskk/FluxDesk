param(
    [switch]$Lite,
    [switch]$TeamPythonAlreadyTested,
    [switch]$PackageOnly,
    [switch]$NoTests,          # For a trial with checks of its own. Whatever goes to others is tested.
    [switch]$VersionedArchive,
    [string]$QtRoot = $env:QT_DIR,
    [string]$OpenSslRoot,
    [string]$ZlibRoot,
    [string]$FFmpegRoot = $env:FFMPEG_ROOT,
    [ValidateRange(1,64)][int]$Jobs = 4,
    [string]$Targets,          # Only these targets, with spaces between them, and no package
    [string]$Tests = '.',      # The tests to run after them, as ctest -R takes them
    [ValidateRange(1,100)][int]$Repeat = 1
)
$ErrorActionPreference='Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$root=(Get-Location).Path
$python=(Get-Command python.exe -ErrorAction Stop).Source
. "$PSScriptRoot\windows-target.ps1"
$target=Get-FluxWindowsTarget $Lite.IsPresent
$arch=$target.Architecture
$build=$target.Build
$edition=$target.Name
$flag=if ($Lite) {'ON'} else {'OFF'}
if (!$OpenSslRoot) { $OpenSslRoot="C:\src\vcpkg\installed\$arch-windows" }
if (!$QtRoot -or !(Test-Path "$QtRoot\bin\Qt6Core.dll") -or !(Test-Path "$OpenSslRoot\include\openssl\ssl.h")) {
    throw "Provide matching $arch Qt and OpenSSL 3 installations with -QtRoot and -OpenSslRoot."
}
# vcpkg keeps both in one folder: vcpkg install openssl:$arch-windows zlib:$arch-windows
if (!$ZlibRoot) { $ZlibRoot=$OpenSslRoot }
if (!(Test-Path "$ZlibRoot\include\zlib.h")) { throw "Provide a matching $arch zlib with -ZlibRoot. VNC servers send compressed pictures." }
$ff=$FFmpegRoot
if (!$Lite -and !$ff) {
    $platform='win64'
    $hash='ee25bbe9f737686b2184ff119cada3f3db3371e73d9a5839c63feaee84537d4e'
    if ($arch -eq 'arm64') {
        $platform='winarm64'
        $hash='dde12c5d3b03a9c1d6aa1084fd792f3071da7009b4b518e51c34e5cddaaee503'
    }
    $sdk="ffmpeg-n8.1.3-1018-g945159fc5b-$platform-lgpl-shared-8.1"
    $ff="$root\third_party\$sdk"
    $archive="$ff.zip"
    if (!(Test-Path $archive)) {
        curl.exe --fail --location --retry 2 --max-time 300 "https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-11-30-12-45/$sdk.zip" -o "$archive.part"
        if ($LASTEXITCODE) { throw 'FFmpeg download failed. Supply a matching shared SDK via -FFmpegRoot.' }
        if ((Get-FileHash "$archive.part" -Algorithm SHA256).Hash -ne $hash) {throw 'FFmpeg archive failed integrity check.'}
        Move-Item -LiteralPath "$archive.part" -Destination $archive
    }
    if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $hash) { throw 'Use the pinned shared LGPL FFmpeg archive. See guides/desktop.md.' }
    tar.exe -xf $archive -C third_party
    if ($LASTEXITCODE) { throw 'FFmpeg extraction failed' }
}
if (!$Lite -and !(Test-Path "$ff\include\libavcodec\avcodec.h")) { throw "Invalid FFmpeg SDK: $ff" }
if (!$PackageOnly) {
    $env:PATH="$QtRoot\bin;$OpenSslRoot\bin;$ZlibRoot\bin;$env:PATH"
    if (!$Lite) { $env:PATH="$ff\bin;$env:PATH" }
    $env:CARGO_BUILD_JOBS=$Jobs
    # Without the order of the targets for moc, more is compiled at once, and one run shows the errors of all parts.
    cmake --fresh -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DCMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF "-DCMAKE_PREFIX_PATH=$QtRoot" "-DQt6_DIR=$QtRoot\lib\cmake\Qt6" "-DOPENSSL_ROOT_DIR=$OpenSslRoot" "-DZLIB_ROOT=$ZlibRoot" -DCMAKE_REQUIRE_FIND_PACKAGE_ZLIB=ON "-DFFMPEG_ROOT=$ff" "-DFLUX_LITE=$flag"
    if ($LASTEXITCODE) { throw 'Configure failed' }
    if ($Targets) {
        cmake --build $build --parallel $Jobs --target ($Targets -split ' ' -ne '')
        if ($LASTEXITCODE) { throw 'Compilation failed' }
        ctest --test-dir $build -R $Tests --verbose --no-tests=error --timeout 300 --repeat "until-fail:$Repeat"
        if ($LASTEXITCODE) { throw 'Tests failed' }
        return
    }
    cmake --build $build --parallel $Jobs '--' -k 0 # Report every compile error, not only the first.
    if ($LASTEXITCODE) { throw 'Compilation failed' }
    if ($NoTests) {
        Write-Output 'The tests run elsewhere. This is no package for others.'
    } elseif ($env:GITHUB_ACTIONS -eq 'true') {
        # Report all failing cases together and keep one complete test report.
        $selection=@()
        if ($Lite -and $TeamPythonAlreadyTested) {
            Write-Output "Python workspace tests passed in Full on this runner. Running every Lite desktop test."
            $selection=@('-LE','^team-python$')
        }
        # Two at once, as most of them wait for something. A shared runner can be slow for a moment, so each gets a
        # second try. ci-run.py names the ones that needed it.
        ctest --test-dir $build @selection --parallel 2 --repeat until-pass:2 --output-on-failure --no-tests=error --timeout 600 --output-junit ci-tests.xml
    } else {
        ctest --test-dir $build --output-on-failure --repeat until-pass:2
    }
    if ($LASTEXITCODE) { throw 'Tests failed' }
}
# Keep earlier portable installs usable while building the next release.
$version=(Get-Item -LiteralPath "$build\$($target.Program).exe").VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Build a versioned FluxDesk executable before packaging.' }
$release=Join-Path "$root\dist\$version" $target.Directory
$stage=Join-Path "$root\$build" ("portable-"+[guid]::NewGuid().ToString('N'))
$out=Join-Path $stage $edition
foreach ($d in @($out,"$out\platforms","$out\tls","$out\multimedia","$out\imageformats","$out\licenses")) {
    New-Item -ItemType Directory -Path $d -Force | Out-Null
}
Copy-Item "$build\$($target.Program).exe" $out
Copy-Item "$build\FluxScreen.exe","$build\FluxService.exe" $out
Copy-Item "$build\FluxPath.exe" $out
Copy-Item "$build\fluxnet.dll" $out
# The programs were signed while they were built, see packaging/details.cmake.
if ($env:FLUX_SIGN_COMMAND) {
    $sign=$env:FLUX_SIGN_COMMAND -split ';'
    & $sign[0] @($sign | Select-Object -Skip 1) "$out\fluxnet.dll"
    if ($LASTEXITCODE) { throw 'Could not sign fluxnet.dll' }
}
Copy-Item "$QtRoot\plugins\platforms\qwindows.dll" "$out\platforms"
Copy-Item "$QtRoot\plugins\tls\qopensslbackend.dll" "$out\tls"
Copy-Item "$QtRoot\plugins\multimedia\windowsmediaplugin.dll" "$out\multimedia"
Copy-Item "$QtRoot\plugins\imageformats\qjpeg.dll" "$out\imageformats"
$libs=@('Multimedia','Core','Gui','Widgets','Network','PrintSupport','Concurrent')
if (!$Lite) {
    if (Test-Path "$QtRoot\bin\Qt6OpenGLWidgets.dll") { $libs+=@('OpenGL','OpenGLWidgets') }
    foreach ($f in 'avcodec-62','avformat-62','avutil-60','swresample-6','swscale-9') { Copy-Item "$ff\bin\$f.dll" $out }
    Copy-Item "$ff\LICENSE.txt" "$out\licenses\FFmpeg.txt"
}
foreach ($f in $libs) { Copy-Item "$QtRoot\bin\Qt6$f.dll" $out }
foreach ($f in 'libcrypto-3','libssl-3') {
    $dll=@(Get-ChildItem -LiteralPath "$OpenSslRoot\bin" -Filter "$f*.dll" -File)
    if ($dll.Count -ne 1) { throw "Expected one release $f DLL in $OpenSslRoot\bin" }
    Copy-Item -LiteralPath $dll[0].FullName -Destination $out
}
# The name of zlib's DLL depends on its version: zlib1.dll, z.dll or libz.dll. The program says which one it needs.
$library=Select-String -LiteralPath "$build\CMakeCache.txt" -Pattern '^ZLIB_LIBRARY(_RELEASE)?:\w+=(.+\.lib)\r?$' | Select-Object -First 1
if (!$library) { throw 'This build found no zlib. Configure it again with this script.' }
$zlib=Join-Path (Split-Path (Split-Path $library.Matches[0].Groups[2].Value)) 'bin'
$needed=@(& $python -I packaging/windows-imports.py --of "$out\$($target.Program).exe")
if ($LASTEXITCODE) { throw 'Could not read which DLLs the program needs.' }
foreach ($dll in $needed -match '^(lib)?z(lib\d?)?\.dll$') { Copy-Item -LiteralPath (Join-Path $zlib $dll) -Destination $out }
# The ARM64 runner and the x64 runner use different MSVC toolsets.
$redist=Join-Path $env:VCToolsRedistDir $arch
$runtimes=@(Get-ChildItem -LiteralPath $redist -Directory -Filter 'Microsoft.VC*.CRT')
if ($runtimes.Count -ne 1) { throw "Expected one MSVC runtime under $redist, found $($runtimes.Count)" }
$crt=$runtimes[0].FullName
Write-Output "Staging $edition $version ($arch) with runtime $crt"
# The ARM64 redist also contains an x64 vcruntime140_1.dll for emulation.
# Native ARM64 applications use vcruntime140.dll. Check every staged PE below.
foreach ($dll in Get-ChildItem -Path "$crt\msvcp140*.dll","$crt\vcruntime140*.dll","$crt\concrt140.dll" -File) {
    if ($arch -eq 'arm64' -and $dll.Name -eq 'vcruntime140_1.dll') { continue }
    Copy-Item -LiteralPath $dll.FullName -Destination $out
}
Copy-Item packaging\licenses\* "$out\licenses"
Copy-Item README.md,LICENSE,NOTICE,TRADEMARKS.md $out
New-Item -ItemType Directory -Path "$out\guides","$out\docs" -Force | Out-Null
Copy-Item guides\desktop.md,guides\teams.md,guides\tailscale.md,guides\distribution.md "$out\guides"
Copy-Item docs\mark.svg "$out\docs"
New-Item -ItemType Directory -Path "$out\team" -Force | Out-Null
Copy-Item team\*.py,team\*.html,team\*.css,team\*.js,team\*.woff2 "$out\team"
Copy-Item -LiteralPath packaging\PolicyDefinitions -Destination "$out" -Recurse -Force
Set-Content -Path "$out\qt.conf" -Encoding Ascii -Value "[Paths]`nPrefix=.`nPlugins=."
$env:PATH="$env:SystemRoot\System32;$env:SystemRoot"
$env:QT_PLUGIN_PATH=''
$env:QT_QPA_PLATFORM_PLUGIN_PATH=''
$env:QT_FORCE_STDERR_LOGGING='1'
Copy-Item "$build\FluxCheck.exe" $out
try {
    Test-FluxWindowsBinaries $out $arch $python
    $smoke=Start-Process -FilePath "$out\$($target.Program).exe" -ArgumentList '--check-runtime' -WindowStyle Hidden -Wait -PassThru
    if ($smoke.ExitCode) { throw "Isolated $edition runtime check failed ($($smoke.ExitCode))" }
    & "$out\FluxCheck.exe"
    if ($LASTEXITCODE) { throw "Isolated $edition self-test failed" }
} finally {
    Remove-Item -LiteralPath "$out\FluxCheck.exe" -Force
}
$final=Join-Path $release $edition
New-Item -ItemType Directory -Path $release -Force | Out-Null
if (Test-Path -LiteralPath $final) {
    # Never fold files from an older install or local user data into a release.
    $previous=Join-Path $stage 'previous'
    Move-Item -LiteralPath $final -Destination $previous
    Write-Output "Previous staging folder preserved at $previous"
}
try {
    Move-Item -LiteralPath $out -Destination $final
} catch {
    if ($previous -and !(Test-Path -LiteralPath $final)) {Move-Item -LiteralPath $previous -Destination $final}
    throw
}
$out=$final
$archive="$root\dist\$edition-$($target.Suffix).zip"
if ($VersionedArchive) { $archive="$release\$edition-$($target.Suffix).zip" }
& $python -B packaging/archive.py $out $archive
if ($LASTEXITCODE) { throw 'Archive creation failed' }
Get-FileHash -Algorithm SHA256 $archive
