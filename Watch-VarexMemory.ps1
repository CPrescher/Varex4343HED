# Run in a separate Windows PowerShell window on the detector PC.
# Reads process and system counters, writes a new local CSV, never controls a detector.
[CmdletBinding()]
param(
    [ValidatePattern('^[a-zA-Z0-9_.-]+$')]
    [string]$ProcessName = 'Varex4343HED',
    [ValidateRange(1,3600)]
    [int]$IntervalSeconds = 10,
    [string]$OutputPath = (Join-Path $env:TEMP ("varex-memory-{0}.csv" -f (Get-Date -Format 'yyyyMMdd-HHmmss')))
)
$ErrorActionPreference = 'Stop'
if (Test-Path -LiteralPath $OutputPath) { throw "File already exists $OutputPath" }
$ProcessName = $ProcessName -replace '\.exe$', ''
Write-Host "Sampling $ProcessName every $IntervalSeconds seconds. Stop with Ctrl+C."
Write-Host "Saving $OutputPath"
$warned = $false
$first = $true
$hashes = @{}
while ($true) {
    $time = [DateTime]::UtcNow.ToString('o')
    $memory = $null
    try {
        $memory = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfOS_Memory -OperationTimeoutSec 5
    } catch {
        if (-not $warned) {
            Write-Warning 'System counters unavailable. Process sampling continues.'
            $warned = $true
        }
    }
    $instances = @(Get-Process -Name $ProcessName -ErrorAction SilentlyContinue)
    if ($instances.Count -eq 0) { $instances = @($null) }
    foreach ($proc in $instances) {
        $row = [ordered]@{
            Utc = $time
            State = 'absent'
            ProcessId = $null
            ExeSHA256 = $null
            PrivateBytes = $null
            WorkingSetBytes = $null
            Handles = $null
            Threads = $null
            AvailableMiB = $memory.AvailableMBytes
            CommittedBytes = $memory.CommittedBytes
            CommitLimitBytes = $memory.CommitLimit
            NonpagedPoolBytes = $memory.PoolNonpagedBytes
            PagesInPerSec = $memory.PagesInputPersec
        }
        if ($null -ne $proc) {
            try {
                $proc.Refresh()
                $row.ProcessId = $proc.Id
                $row.PrivateBytes = $proc.PrivateMemorySize64
                $row.WorkingSetBytes = $proc.WorkingSet64
                $row.Handles = $proc.HandleCount
                $row.Threads = $proc.Threads.Count
                $row.State = 'running'
                $key = "$($proc.Id)-$($proc.StartTime.Ticks)"
                if (-not $hashes.ContainsKey($key)) {
                    try {
                        $hashes[$key] = (Get-FileHash -LiteralPath $proc.Path -Algorithm SHA256).Hash
                    } catch {
                        $hashes[$key] = 'unavailable'
                    }
                }
                $row.ExeSHA256 = $hashes[$key]
            } catch {
                $row.State = 'unavailable'
            } finally {
                $proc.Dispose()
            }
        }
        if ($first) {
            [pscustomobject]$row | Export-Csv -LiteralPath $OutputPath -NoTypeInformation -NoClobber
            $first = $false
        } else {
            [pscustomobject]$row | Export-Csv -LiteralPath $OutputPath -NoTypeInformation -Append
        }
    }
    Start-Sleep -Seconds $IntervalSeconds
}
