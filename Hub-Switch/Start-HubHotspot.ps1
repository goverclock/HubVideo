# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
param(
    [string]$Library = "$env:USERPROFILE/Desktop/hubshare",
    [string]$SourceTools = "$PSScriptRoot/source",
    [string]$Python = "python"
)
$ErrorActionPreference = 'Stop'
$workspace = (Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$state = Join-Path $workspace '.HubVideo-build/hotspot'
$hotspotScript = Join-Path $PSScriptRoot 'hub_hotspot.py'
$mutex = [Threading.Mutex]::new($false, 'Local\HubVideoHotspot')
try {
    try { $acquired = $mutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $acquired = $true }
    if (!$acquired) {
        Write-Output "Hub Hotspot is already running."
        return
    }
    & $Python -X utf8 $hotspotScript --library $Library --source-tools $SourceTools --state $state
    if ($LASTEXITCODE) { throw "Hub Hotspot exited with code $LASTEXITCODE" }
} finally {
    if ($acquired) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}
