# What the Windows runner has left, printed before and after the test steps.
# Report only: it always exits 0 (A363, docs/findings/build-windows-ci.md item 4).
#
# build-windows sometimes dies with "The hosted runner lost communication with
# the server" and GitHub then keeps no log, so nothing measured during such a
# run can be read. What can be read is every run that survives: if the tests
# come close to the machine's memory or fill its disk there, that is the cause;
# if they stay far from both, it is something else.
#
# commit_peak is the most memory Windows had promised at any moment since the
# machine started, so the "after" line covers everything the tests did.
param([Parameter(Mandatory = $true)][string]$Label)
$ErrorActionPreference = 'Stop'

function Show-State([string]$What, [scriptblock]$Read) {
    try { Write-Output "[machine-state] $Label ${What}: $(& $Read)" }
    catch { Write-Output "[machine-state] $Label ${What}: UNMEASURABLE ($($_.Exception.Message -replace '\s+', ' '))" }
}

Show-State 'memory' {
    Add-Type -Namespace NaabCI -Name Perf -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)]
public struct Info {
    public uint cb;
    public UIntPtr CommitTotal, CommitLimit, CommitPeak, PhysicalTotal, PhysicalAvailable;
    public UIntPtr SystemCache, KernelTotal, KernelPaged, KernelNonpaged, PageSize;
    public uint HandleCount, ProcessCount, ThreadCount;
}
[DllImport("psapi.dll", SetLastError = true)]
public static extern bool GetPerformanceInfo(out Info info, uint size);
'@
    $i = New-Object 'NaabCI.Perf+Info'
    $size = [Runtime.InteropServices.Marshal]::SizeOf($i)
    if (-not [NaabCI.Perf]::GetPerformanceInfo([ref]$i, $size)) { throw 'GetPerformanceInfo failed' }
    $mb = { param($pages) [math]::Round($pages.ToUInt64() * $i.PageSize.ToUInt64() / 1MB) }
    "commit_peak=$(& $mb $i.CommitPeak)MB commit_now=$(& $mb $i.CommitTotal)MB commit_limit=$(& $mb $i.CommitLimit)MB " +
    "ram=$(& $mb $i.PhysicalTotal)MB ram_free=$(& $mb $i.PhysicalAvailable)MB " +
    "processes=$($i.ProcessCount) threads=$($i.ThreadCount) handles=$($i.HandleCount)"
}

Show-State 'disk' {
    (Get-PSDrive -PSProvider FileSystem | Where-Object { $_.Free } |
        ForEach-Object { "$($_.Name)_free=$([math]::Round($_.Free / 1GB, 1))GB" }) -join ' '
}

# What a suite could have left running; an empty list is an answer too.
Show-State 'test processes' {
    $p = @(Get-Process -Name naab-lang, naab-gov, python, python3, bash, sh, node, curl -ErrorAction SilentlyContinue)
    "count=$($p.Count) " + (($p | Group-Object ProcessName | ForEach-Object { "$($_.Name)=$($_.Count)" }) -join ' ')
}
exit 0
