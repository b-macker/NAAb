# Builds and packs the Windows download that needs nothing installed, and the app
# made with it, into build\: NAME.zip (naab-lang.exe, naab-gov.exe and
# naab-licenses.txt), the one-file app APP, and a checksum of each. release.yml
# and ci.yml both call it, so the files CI checks are made the way the released
# ones are.
#
#   package_windows_portable.ps1 -Name naab-windows-x86_64-portable -App codebase_qa-windows-x86_64.exe
#
# SQLite, OpenSSL and curl are linked in from vcpkg's static libraries, and so is
# Microsoft's C++ runtime: the other Windows download needs its DLLs beside it
# and the Visual C++ Redistributable, which one file cannot bring. curl uses
# Windows' own HTTPS and its list of certificates.
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][string]$App
)
$ErrorActionPreference = 'Stop'
$triplet = 'x64-windows-static'
$vcpkg = if ($env:VCPKG_INSTALLATION_ROOT) { $env:VCPKG_INSTALLATION_ROOT } else { 'C:\vcpkg' }
$out = 'build'
$build = 'build\portable-obj'
$stage = 'build\portable'

function Run([string]$program, [string[]]$list) {
    & $program @list
    if ($LASTEXITCODE -ne 0) { throw "$program failed with exit $LASTEXITCODE" }
}

# Visual Studio is found, not named (see ci.yml's MSVC Build Check), and its
# environment taken over: what vcvars64.bat sets.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the x64 C++ tools was found' }
foreach ($line in (& cmd /c "call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set")) {
    $key, $value = $line -split '=', 2
    if ($key -and $value) { Set-Item -Path "env:$key" -Value $value }
}
Get-Command cl | Out-Null

Run (Join-Path $vcpkg 'vcpkg.exe') @('install', 'sqlite3', 'openssl', 'curl', '--triplet', $triplet)
Run 'cmake' @('-S', '.', '-B', $build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_C_COMPILER=cl', '-DCMAKE_CXX_COMPILER=cl',
    "-DCMAKE_TOOLCHAIN_FILE=$($vcpkg -replace '\\', '/')/scripts/buildsystems/vcpkg.cmake",
    "-DVCPKG_TARGET_TRIPLET=$triplet",
    '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded',
    '-DABSL_MSVC_STATIC_RUNTIME=ON', '-DENABLE_HARDENING=OFF')
Run 'ninja' @('-C', $build, 'naab-lang', 'naab-gov')

# What each needs from the machine: Windows' own parts and nothing else.
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Path $stage | Out-Null
foreach ($exe in 'naab-lang.exe', 'naab-gov.exe') {
    $dlls = @(& dumpbin /nologo /dependents (Join-Path $build $exe) | ForEach-Object { $_.Trim() } |
              Where-Object { $_ -match '^\S+\.dll$' })
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed on $exe" }
    if ($dlls -notcontains 'KERNEL32.dll') { throw "dumpbin lists no KERNEL32.dll for ${exe}: its answer cannot be read" }
    $other = @($dlls | Where-Object {
        $_ -match '^(vcruntime|msvcp|concrt|vccorlib|vcomp|libgcc|libstdc)' -or
        ($_ -notmatch '^(api|ext)-ms-' -and -not (Test-Path (Join-Path $env:WINDIR "System32\$_"))) })
    if ($other) { throw "$exe still needs $($other -join ', ')" }
    Write-Host "$exe needs only Windows: $($dlls -join ', ')"
    Copy-Item (Join-Path $build $exe) $stage
}

# vcpkg keeps the licence of each library it installed as share\LIBRARY\copyright.
$also = @()
$libraries = @(Get-ChildItem (Join-Path $vcpkg "installed\$triplet\share\*\copyright") | ForEach-Object { $_.Directory.Name })
foreach ($wanted in 'curl', 'openssl', 'sqlite3') {
    if ($libraries -notcontains $wanted) { throw "vcpkg holds no licence text of $wanted" }
}
foreach ($library in $libraries) {
    $also += @('--also', "$library=$(Join-Path $vcpkg "installed\$triplet\share\$library\copyright")")
}
Run 'python' (@((Join-Path $PSScriptRoot 'licenses.py'), (Join-Path $stage 'naab-licenses.txt')) + $also)

$zip = Join-Path $out "$Name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
Run (Join-Path $stage 'naab-lang.exe') @('build', 'examples\codebase_qa\codebase_qa.naab', '-o', (Join-Path $out $App))
foreach ($file in "$Name.zip", $App) {
    $hash = (Get-FileHash (Join-Path $out $file) -Algorithm SHA256).Hash.ToLowerInvariant()
    # As sha256sum writes it, so that either system's tools can check it.
    [IO.File]::WriteAllText((Join-Path (Resolve-Path $out) "$file.sha256"), "$hash  $file`n")
    Write-Host "$hash  $file"
}
