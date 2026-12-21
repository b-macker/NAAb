# Packages the Windows release zip (A279, the owner's decision of 2026-12-21):
# naab-lang.exe and naab-gov.exe, and every DLL they import that the system
# does not provide -- vcpkg's OpenSSL, curl, SQLite and zlib, found by reading
# each binary's imports with dumpbin, recursively. The zip used to hold the two
# binaries alone, which import those DLLs, so it could not start on a machine
# without vcpkg (traced 2026-12-11; never run until check_windows_zip.ps1).
#
# Run where dumpbin is on PATH (after vcvars64.bat). A DLL found in neither the
# build directory, vcpkg's bin directory nor System32 stops the job, naming it:
# a zip that would not start is never written. The MSVC runtime (VCRUNTIME140,
# MSVCP140, ...) is not shipped: it is the Visual C++ Redistributable, which the
# zip's README names. -BinariesOnly writes the binaries alone: the control
# check_windows_zip.ps1 -ExpectFail runs, to show its clean PATH lacks the DLLs.
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$Zip,
    [switch]$BinariesOnly
)
$ErrorActionPreference = 'Stop'

$bins = @('naab-lang.exe', 'naab-gov.exe')
$vcpkgRoot = if ($env:VCPKG_INSTALLATION_ROOT) { $env:VCPKG_INSTALLATION_ROOT } else { 'C:\vcpkg' }
$vcpkgBin = Join-Path $vcpkgRoot 'installed\x64-windows\bin'
$sys32 = Join-Path $env:WINDIR 'System32'

function Get-Imports([string]$path) {
    $out = & dumpbin /nologo /dependents $path
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed on $path" }
    return @($out | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^\S+\.dll$' })
}

$stage = Join-Path $BuildDir 'zipstage'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Path $stage | Out-Null
foreach ($b in $bins) { Copy-Item -Path (Join-Path $BuildDir $b) -Destination $stage }

$shipped = [ordered]@{}
$runtime = [ordered]@{}
if (-not $BinariesOnly) {
    $queue = [System.Collections.Generic.Queue[string]]::new()
    foreach ($b in $bins) { $queue.Enqueue((Join-Path $stage $b)) }
    while ($queue.Count -gt 0) {
        $f = $queue.Dequeue()
        foreach ($dll in (Get-Imports $f)) {
            $key = $dll.ToLowerInvariant()
            if ($shipped.Contains($key) -or $runtime.Contains($key)) { continue }
            if ($key -match '^(api|ext)-ms-') { continue }          # API sets: the system's
            if ($key -match '^(vcruntime|msvcp|concrt|vccorlib|vcomp)\d') { $runtime[$key] = $dll; continue }
            $src = @((Join-Path $BuildDir $dll), (Join-Path $vcpkgBin $dll)) |
                   Where-Object { Test-Path $_ } | Select-Object -First 1
            if ($src) {
                Copy-Item -Path $src -Destination $stage
                $shipped[$key] = $dll
                $queue.Enqueue((Join-Path $stage $dll))
                continue
            }
            if (Test-Path (Join-Path $sys32 $dll)) { continue }      # the system's own
            throw "$f imports $dll, found in neither $BuildDir, $vcpkgBin nor $sys32"
        }
    }
    Write-Host ("Shipped beside the binaries: " + (($shipped.Values) -join ', '))
    Write-Host ("Not shipped (Visual C++ Redistributable): " + (($runtime.Values) -join ', '))
    $readme = @(
        'NAAb for Windows x86_64',
        '',
        'naab-lang.exe and naab-gov.exe, with the DLLs they import beside them:',
        ('  ' + (($shipped.Values) -join ', ')),
        'Keep the files together in one folder.',
        '',
        'They also need the Microsoft Visual C++ Redistributable (x64), which',
        ('provides ' + (($runtime.Values) -join ', ') + '.')
    )
    Set-Content -Path (Join-Path $stage 'README-windows.txt') -Value $readme -Encoding ascii
}

if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $Zip
Write-Host "Wrote $Zip"
