# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
param([string]$Python = "python")
$ErrorActionPreference = 'Stop'
$runtime = (Resolve-Path -LiteralPath "$PSScriptRoot/../.hub-switch-build").Path
$config = (Resolve-Path -LiteralPath "$runtime/hub-video.local.json").Path
$source = (Resolve-Path -LiteralPath "$PSScriptRoot/hub_video.py").Path
$settings = Get-Content -Raw -LiteralPath $config | ConvertFrom-Json
$port = [int]$settings.port
$bind = [ipaddress]::Parse($settings.bind)

function Test-HubListener {
    $socket = [Net.Sockets.TcpClient]::new()
    try { $socket.Connect($bind, $port); return $true }
    catch { return $false }
    finally { $socket.Dispose() }
}

if (Test-HubListener) {
    $mediaUrl = "http://$($bind.IPAddressToString):$port/$($settings.token)"
    Add-Type -AssemblyName System.Net.Http
    $http = [Net.Http.HttpClient]::new()
    $http.Timeout = [TimeSpan]::FromSeconds(3)
    try {
        $response = $http.GetAsync($mediaUrl).GetAwaiter().GetResult()
        if (!$response.IsSuccessStatusCode -or $response.Content.ReadAsStringAsync().GetAwaiter().GetResult() -notlike '*<title>Hub</title>*') {
            throw 'The port is already occupied by a different service'
        }
    } finally { $http.Dispose() }
    "HubVideo is already running at $($bind.IPAddressToString):$port"
    return
}

$arguments = @('-X', 'utf8', ('"' + $source + '"'), '--config', ('"' + $config + '"'))
$process = Start-Process -FilePath $Python -ArgumentList $arguments -WindowStyle Hidden -PassThru
for ($attempt = 0; $attempt -lt 25 -and !$process.HasExited; $attempt++) {
    if (Test-HubListener) {
        "HubVideo started at $($bind.IPAddressToString):$port (PID $($process.Id))"
        return
    }
    Start-Sleep -Milliseconds 200
}
throw 'HubVideo did not start. Check that this PC still uses the LAN address in the config.'
