# Probe (not merged). win.ps1 -Exe PATH -Label NAME -Deps DIR
param([string]$Exe, [string]$Label, [string]$Deps = '')
$ErrorActionPreference = 'Continue'
Add-Type -Namespace Naab -Name Win -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint SetErrorMode(uint mode);
'@
[void][Naab.Win]::SetErrorMode(3)
function Say($a, $b) { Write-Host "RESULT windows $Label | $a | $b" }
$d = Join-Path $env:RUNNER_TEMP ('p' + [guid]::NewGuid().ToString('N')); New-Item -ItemType Directory $d | Out-Null
Copy-Item $Exe (Join-Path $d 'naab.exe')
[IO.File]::WriteAllText((Join-Path $d 'h.naab'), 'main { print("APP_OK") }')
New-Item -ItemType Directory (Join-Path $d 'net') | Out-Null
[IO.File]::WriteAllText((Join-Path $d 'net\govern.json'), '{"version":"5.0","mode":"audit","capabilities":{"network":{"enabled":true}}}')
[IO.File]::WriteAllText((Join-Path $d 'net\h.naab'), "use http`nmain { let r = http.get(`"https://api.github.com/zen`")`n print(`"HTTPS_STATUS `" + string(r)) }")
$bytes = [IO.File]::ReadAllBytes((Join-Path $d 'naab.exe')); $pay = New-Object byte[] 200000; (New-Object Random 7).NextBytes($pay)
[IO.File]::WriteAllBytes((Join-Path $d 'app.exe'), $bytes + $pay)
$old = $env:PATH; $env:PATH = "$env:WINDIR\System32;$env:WINDIR"
function Go($exe, $argv) { Push-Location $d; $o = (& (Join-Path $d $exe) @argv 2>&1 | Out-String); $c = $LASTEXITCODE; Pop-Location; return @($c, $o) }
function Runs($exe) { $r = Go $exe @('--no-governance', 'h.naab'); if ($r[1] -match 'APP_OK') { 'runs' } else { "does NOT run (exit $($r[0]): $(($r[1] -replace '\s+',' ').Trim() | ForEach-Object { $_.Substring(0, [Math]::Min(110, $_.Length)) }))" } }
Say 'alone in a folder' (Runs 'naab.exe')
Say 'size' $bytes.Length
if ($Deps) { Copy-Item (Join-Path $Deps '*.dll') $d; Say 'with its DLLs beside it' (Runs 'naab.exe') }
Say 'with data added' (Runs 'app.exe')
$r = Go 'naab.exe' @('run', '--allow-network', 'net\h.naab'); Say 'https' (([regex]::Matches($r[1], '(?i)"?status(_code)?"?: *\d+|certificate[^.]{0,60}|ssl[^.]{0,60}|error[^.]{0,80}') | Select-Object -First 1).Value)
$env:PATH = $old
$mp = 'C:\Program Files\Windows Defender\MpCmdRun.exe'
if (Test-Path $mp) {
  $e = Join-Path $d 'eicar.txt'; [IO.File]::WriteAllText($e, ('X5O!P%@AP[4\PZX54(P^)7CC)7}$' + 'EICAR-STANDARD-' + 'ANTIVIRUS-TEST-FILE!$H+H*'))
  foreach ($f in @('eicar.txt', 'naab.exe', 'app.exe')) { $o = (& $mp -Scan -ScanType 3 -File (Join-Path $d $f) -DisableRemediation 2>&1 | Out-String); Say "Defender on $f" ("exit $LASTEXITCODE " + (($o -replace '\s+', ' ').Trim() | ForEach-Object { $_.Substring(0, [Math]::Min(140, $_.Length)) })) }
} else { Say 'Defender' 'not on this machine: UNMEASURABLE' }
exit 0
