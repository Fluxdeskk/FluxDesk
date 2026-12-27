# Shared by portable and MSIX packaging. Both execute native build products.
function Get-FluxWindowsTarget([bool]$IsLite) {
    $arch=$env:VSCMD_ARG_TGT_ARCH
    if ($arch -notin 'x64','arm64') {
        throw 'Use a Visual Studio x64 or ARM64 developer shell matching the installed Qt kit.'
    }
    $build='build'
    $program='FluxDesk'
    $suffix='win64'
    $directory=''
    if ($IsLite) { $build+='-lite' }
    if ($arch -eq 'arm64') { $build+='-arm64'; $suffix='win-arm64'; $directory='arm64' }
    # A branded build (packaging/brand.py) names the program, its folder and the packages.
    $named=Join-Path (Split-Path $PSScriptRoot) "$build\brand\program"
    if (Test-Path -LiteralPath $named) {
        $program=([IO.File]::ReadAllText($named)).Trim()
        if ($program -cnotmatch '^[A-Za-z][A-Za-z0-9-]{0,39}\z') {throw 'Invalid program name in brand\program.'}
    }
    $name=$program
    if ($IsLite) { $name+='-Lite' }
    [PSCustomObject]@{Architecture=$arch;Build=$build;Name=$name;Program=$program;Suffix=$suffix;Directory=$directory}
}

# Every program and DLL is for this processor and finds the DLLs it needs, in the folder or in Windows.
function Test-FluxWindowsBinaries([string]$Folder,[string]$Architecture,[string]$Python='python.exe') {
    $machine=@{x64=0x8664;arm64=0xaa64}[$Architecture]
    foreach ($file in Get-ChildItem -LiteralPath $Folder -File -Recurse) {
        if ($file.Extension -notin '.exe','.dll') {continue}
        $reader=[IO.BinaryReader]::new([IO.File]::OpenRead($file.FullName))
        try {
            if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid executable $file" }
            $reader.BaseStream.Position=60
            $reader.BaseStream.Position=$reader.ReadUInt32()
            if ($reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE signature in $($file.FullName)" }
            $actual=$reader.ReadUInt16()
            if ($actual -ne $machine) {
                throw ("Expected {0} (0x{1:X4}), found 0x{2:X4} in {3}" -f $Architecture,$machine,$actual,$file.FullName)
            }
        } finally { $reader.Dispose() }
    }
    & $Python -I (Join-Path $PSScriptRoot 'windows-imports.py') $Folder | Out-Host
    if ($LASTEXITCODE) { throw "A DLL is missing in $Folder" }
}
