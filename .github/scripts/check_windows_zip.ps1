# Checks that the Windows release zip runs on a machine without vcpkg (A279):
# it is unpacked into a fresh directory, PATH is cut to the Windows directories,
# and each binary is started. A DLL a binary imports and the zip lacks stops the
# process before main (exit 0xC0000135, STATUS_DLL_NOT_FOUND).
#
# -ExpectFail is the control, run on package_windows.ps1 -BinariesOnly: that zip
# must fail with exactly that code, or this environment still finds the DLLs
# somewhere and the real check proves nothing. Windows' hard-error dialog is
# switched off for the children (SetErrorMode, inherited) and each start is
# bounded, so a missing DLL cannot hold the job.
param(
    [Parameter(Mandatory = $true)][string]$Zip,
    [switch]$ExpectFail
)
$ErrorActionPreference = 'Stop'
Add-Type -Namespace Naab -Name Win -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint SetErrorMode(uint mode);
'@
[void][Naab.Win]::SetErrorMode(0x0001 -bor 0x0002)   # SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX

$base = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }
$dir = Join-Path $base ('naab-zipcheck-' + [guid]::NewGuid().ToString('N'))
Expand-Archive -Path $Zip -DestinationPath $dir
Set-Content -Path (Join-Path $dir 'hello.naab') -Value 'main { print("ZIP_OK") }' -Encoding ascii
$env:PATH = "$env:WINDIR\System32;$env:WINDIR"

function Invoke-Bounded([string]$exe, [string[]]$argv) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new($exe)
    foreach ($a in $argv) { $psi.ArgumentList.Add($a) }
    $psi.WorkingDirectory = $dir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(60000)) { $p.Kill($true); throw "$exe $argv did not finish in 60 s" }
    return @{ Code = $p.ExitCode; Out = $outTask.Result + $errTask.Result }
}

$notFound = -1073741515   # 0xC0000135
$runs = @(
    @{ Exe = 'naab-lang.exe'; Args = @('version'); Want = 'HTTPS for naab-lang api: available' },
    @{ Exe = 'naab-gov.exe';  Args = @('--version'); Want = '' },
    @{ Exe = 'naab-lang.exe'; Args = @('--no-governance', 'hello.naab'); Want = 'ZIP_OK' }
)
$failed = 0
foreach ($r in $runs) {
    $res = Invoke-Bounded (Join-Path $dir $r.Exe) $r.Args
    $label = "$($r.Exe) $($r.Args -join ' ')"
    if ($ExpectFail) {
        if ($res.Code -eq $notFound) { Write-Host "CONTROL ok: $label stops before main without its DLLs (0xC0000135)" }
        else { Write-Host "CONTROL FAILED: $label exited $($res.Code), not 0xC0000135: this PATH still finds the DLLs"; $failed++ }
    } else {
        if ($res.Code -eq 0 -and ($r.Want -eq '' -or $res.Out.Contains($r.Want))) { Write-Host "ok: $label" }
        else { Write-Host "FAILED: $label exited $($res.Code)"; Write-Host $res.Out; $failed++ }
    }
}
if (-not $ExpectFail) {
    # The licence texts of NAAb, of what is inside the binaries and of the DLLs
    # beside them (A368).
    $texts = Join-Path $dir 'naab-licenses.txt'
    $lines = if (Test-Path $texts) { @(Get-Content $texts) } else { @() }
    foreach ($part in @('NAAb', 'Abseil', 'RE2', 'openssl', 'curl', 'sqlite3', 'zlib')) {
        if ($lines -ccontains $part) { Write-Host "ok: it carries the licence of $part" }
        else { Write-Host "FAILED: it lacks the licence of $part"; $failed++ }
    }
}
Remove-Item -Recurse -Force $dir
if ($failed -ne 0) { exit 1 }
