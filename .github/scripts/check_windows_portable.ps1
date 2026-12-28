# Runs the Windows download that needs nothing installed, and the app made with
# it, as someone has them who downloaded them: each alone in a new folder, PATH
# cut to the Windows directories. That neither needs a DLL Windows does not have,
# the C++ runtime above all, was read from the programs when they were built
# (package_windows_portable.ps1); this runner has that runtime, so starting them
# here cannot show it.
#
#   check_windows_portable.ps1 -Zip FILE.zip -App APP.exe
param(
    [Parameter(Mandatory = $true)][string]$Zip,
    [Parameter(Mandatory = $true)][string]$App
)
$ErrorActionPreference = 'Stop'
$base = Join-Path $(if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }) ('naab ' + [guid]::NewGuid().ToString('N'))
$naab = Join-Path $base 'naab'; $project = Join-Path $base 'project'; $keyed = Join-Path $base 'keyed'; $down = Join-Path $base 'down'
foreach ($d in $naab, $project, $keyed, $down) { New-Item -ItemType Directory -Path $d | Out-Null }
Expand-Archive -Path $Zip -DestinationPath $naab
$ask = Join-Path $down 'ask me.exe'
Copy-Item $App $ask
$env:PATH = "$env:WINDIR\System32;$env:WINDIR"
$utf8 = [Text.UTF8Encoding]::new($false)
function Put([string]$path, [string]$text) { [IO.File]::WriteAllText($path, $text, $utf8) }

$script:failed = 0
# Starts EXE in FOLDER with no input.
function Start-There([string]$exe, [string[]]$list, [string]$folder, [hashtable]$set) {
    $psi = [Diagnostics.ProcessStartInfo]::new($exe)
    foreach ($a in $list) { $psi.ArgumentList.Add($a) }
    foreach ($k in $set.Keys) { $psi.Environment[$k] = $set[$k] }
    $psi.WorkingDirectory = $folder; $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true; $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    return $p
}
# Runs EXE in FOLDER with no input and expects an exit status and a text.
function Expect([string]$what, [int]$status, [string]$text, [string]$exe, [string[]]$list, [string]$folder, [hashtable]$set = @{}) {
    $p = Start-There $exe $list $folder $set
    $o = $p.StandardOutput.ReadToEndAsync(); $e = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(120000)) { $p.Kill($true); Write-Host "FAILED: $what did not finish in 120 s"; $script:failed++; return }
    $said = $o.Result + $e.Result
    if ($p.ExitCode -eq $status -and $said.Contains($text)) { Write-Host "ok: $what"; return }
    Write-Host "FAILED: $what (exit $($p.ExitCode), wanted $status and '$text')"
    Write-Host (($said -split "`n" | Select-Object -First 20 | ForEach-Object { "    $_" }) -join "`n")
    $script:failed++
}

$lang = Join-Path $naab 'naab-lang.exe'
Put (Join-Path $naab 'hello.naab') 'main { print("ZIP_OK") }'
Put (Join-Path $naab 'govern.json') '{"version": "5.0", "mode": "audit", "capabilities": {"network": {"enabled": true}}}'
Put (Join-Path $naab 'h.naab') "use http`nmain { let r = http.get(`"https://github.com/robots.txt`")`n  print(`"STATUS_`" + string(r.get(`"status`"))) }"
Expect 'naab-lang runs a program' 0 'ZIP_OK' $lang @('run', 'hello.naab') $naab
Expect 'naab-gov starts' 0 '' (Join-Path $naab 'naab-gov.exe') @('--version') $naab
Expect 'naab-lang api can serve HTTPS' 0 'HTTPS for naab-lang api: available' $lang @('version') $naab
Expect 'an HTTPS address answers' 0 'STATUS_200' $lang @('run', '--allow-network', 'h.naab') $naab
$texts = @(Get-Content (Join-Path $naab 'naab-licenses.txt'))
foreach ($part in 'NAAb', 'Abseil', 'RE2', 'openssl', 'curl', 'sqlite3', 'zlib') {
    if ($texts -ccontains $part) { Write-Host "ok: it carries the licence of $part" }
    else { Write-Host "FAILED: it lacks the licence of $part"; $script:failed++ }
}

# An app made here, by the compiler the downloads are built with: a module in
# another folder, shared rules, and a letter outside ASCII in the folder's name.
$own = Join-Path $base ('Zo' + [char]0xEB); $src = Join-Path $own 'p'
foreach ($d in 'shared', 'p/bots', 'p/lib') { New-Item -ItemType Directory -Path (Join-Path $own $d) | Out-Null }
Put (Join-Path $own 'shared/base.json') '{"capabilities": {"env_vars": {"blocked_read": ["CHECK_SECRET"]}}}'
Put (Join-Path $src 'govern.json') '{"extends": "../shared/base.json", "mode": "enforce"}'
Put (Join-Path $src 'lib/two.naab') 'export fn two(x) { return x + 2 }'
Put (Join-Path $src 'bots/ask.naab') "use env`nimport {two} from `"../lib/two.naab`"`nmain { print(`"MODULE_`" + string(two(40)))`n  print(env.get(`"CHECK_SECRET`")) }"
$made = Join-Path $own 'made.exe'
Expect 'naab-lang build makes an app' 0 'Inside it' $lang @('build', 'bots/ask.naab', '-o', $made) $src
Remove-Item -Recurse -Force $src, (Join-Path $own 'shared')
Expect 'it finds its module inside itself' 3 'MODULE_42' $made @() $project @{ CHECK_SECRET = 'not-shown' }
Expect 'and keeps the shared rules' 3 'blocked_read' $made @() $project @{ CHECK_SECRET = 'not-shown' }
# Windows gives a program started by a long path that path with \\?\ in front.
# naab-lang there says whether this machine starts a program by such a name.
$long = Join-Path $base (('d' * 120) + '\' + ('e' * 120))
foreach ($there in $down, $long) {
    $named = '\\?\' + $there
    try {
        [IO.Directory]::CreateDirectory($named) | Out-Null
        [IO.File]::Copy($lang, "$named\lang.exe"); [IO.File]::Copy($made, "$named\made.exe")
        $p = Start-There "$named\lang.exe" @('version') $project @{}
        $starts = $p.WaitForExit(120000) -and $p.ExitCode -eq 0
    } catch { $starts = $false; Write-Host "    $_" }
    if ($starts) { Expect "started by a name of $($named.Length) letters with \\?\ in front" 3 'MODULE_42' "$named\made.exe" @() $project @{ CHECK_SECRET = 'not-shown' } }
    else { Write-Host "NOT MEASURED: Windows does not start a program by a name of $($named.Length) letters with \\?\ in front" }
}

Put (Join-Path $project 'main.py') "def add(a, b): return a + b`n"
Put (Join-Path $keyed 'main.py') "def add(a, b): return a + b`n"
Put (Join-Path $keyed 'config.json') ('{"key": "' + 'sk-ant-api03-' + ('a' * 48) + '"}')
$key = @{ GEMINI_API_KEY = 'not-a-key' }
Expect 'the app shows what is in it' 5 'codebase_qa.naab' $ask @() $project @{ NAAB_APP_INSPECT = '1' }
Expect 'it carries the licence texts' 5 'naab-licenses.txt' $ask @() $project @{ NAAB_APP_INSPECT = '1' }
Expect 'without a key it names the variable' 1 'GEMINI_API_KEY' $ask @() $project
Expect 'it reads the folder it is started in, and says when no model answers' 1 'Loaded 1 file' $ask @() $project $key
Expect 'it refuses another folder' 3 'filesystem' $ask @("$env:WINDIR\System32\drivers\etc") $project $key
Expect 'a folder with a key in it is refused' 3 'no_secrets' $ask @() $keyed $key
Expect 'naab-lang inspect reads it' 0 'is the same as this one' $lang @('inspect', $ask) $naab
$left = @(Get-ChildItem -Force $project | Where-Object { $_.Name -ne 'main.py' })
if ($left) { Write-Host "FAILED: it left files behind: $($left.Name -join ', ')"; $script:failed++ } else { Write-Host 'ok: it leaves nothing behind' }
$bytes = [IO.File]::ReadAllBytes($ask)
$short = Join-Path $down 'short.exe'
[Array]::Resize([ref]$bytes, $bytes.Length - 1)
[IO.File]::WriteAllBytes($short, $bytes)
Expect 'one byte short, it runs nothing' 4 'damaged' $short @() $project $key

Remove-Item -Recurse -Force $base
if ($script:failed -ne 0) { exit 1 }
