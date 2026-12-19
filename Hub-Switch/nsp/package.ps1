param([Parameter(Mandatory)][string]$BuildRoot,
      [Parameter(Mandatory)][string]$KeyArchive)
$ErrorActionPreference = 'Stop'
$workspace = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$buildRootPath = (Resolve-Path -LiteralPath $BuildRoot).Path
$build = "$buildRootPath/build"
$base = "$build/package"
$version = (Get-Content -Raw -LiteralPath "$buildRootPath/VERSION").Trim()
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid version' }
$pack = (Resolve-Path -LiteralPath "$workspace/deps/Carafe/hacbrewpack.exe").Path
$reader = (Resolve-Path -LiteralPath "$workspace/deps/NTON/nton/bin/nstool.exe").Path
$python = "python"
New-Item -ItemType Directory -Force "$workspace/NSP" | Out-Null
$dest = "$workspace/NSP/HubVideo-$version.nsp"
$nspDir = "$build/output"
$verification = ("$build/verification").Replace('\', '/')
$keyfile = Join-Path ([IO.Path]::GetTempPath()) ('HubVideo-' + [guid]::NewGuid().ToString('N') + '.keys')
if ((Test-Path -LiteralPath $dest) -or (Test-Path -LiteralPath $nspDir)) { throw 'Output already exists' }

function Assert-FileMatch([string]$a,[string]$b) {
    if ((Get-FileHash -LiteralPath $a).Hash -ne (Get-FileHash -LiteralPath $b).Hash) {
        throw "Packaged file differs: $([IO.Path]::GetFileName($b))"
    }
}

function Read-Section($archive,[string]$part,[string]$out) {
    [IO.Directory]::CreateDirectory($out) | Out-Null
    $null = & $reader -k $keyfile -x $part $out $archive.FullName 2>&1
    if ($LASTEXITCODE) { throw "Could not check NCA section $part" }
}

try {
    $zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $KeyArchive).Path)
    try {
        $matchesInZip = @($zip.Entries | Where-Object Name -CEQ 'prod.keys')
        if ($matchesInZip.Count -ne 1 -or $matchesInZip[0].Length -gt 1048576) { throw 'Unexpected local key archive' }
        $text = [IO.StreamReader]::new($matchesInZip[0].Open())
        try {
            $fields = [Collections.Generic.List[string]]::new()
            while ($null -ne ($line = $text.ReadLine())) {
                if ($line -match '^\s*header_key\s*=\s*[0-9a-f]{64}\s*$' -or
                    $line -match '^\s*key_area_key_application_00\s*=\s*[0-9a-f]{32}\s*$') {
                    $fields.Add($line.Trim())
                }
            }
        } finally { $text.Dispose() }
        if ($fields.Count -ne 2) { throw 'Missing local packaging fields' }
        [IO.File]::WriteAllLines($keyfile, $fields, [Text.Encoding]::ASCII)
    } finally { $zip.Dispose() }

    $opts = @('--keyset', $keyfile, '--titleid', '05C820C3AA1E0000', '--exefsdir', "$base/exefs",
        '--romfsdir', "$base/romfs", '--controldir', "$base/control", '--logodir', "$base/logo",
        '--tempdir', "$build/temp", '--ncadir', "$build/nca", '--backupdir', "$build/backup", '--nspdir', $nspDir)
    $null = & $pack @opts 2>&1
    if ($LASTEXITCODE) { throw "NSP packaging failed (exit $LASTEXITCODE)" }
    $nsp = @(Get-ChildItem -LiteralPath $nspDir -File -Filter '*.nsp')
    if ($nsp.Count -ne 1) { throw 'Expected one NSP file' }
    & $python "$PSScriptRoot/verify.py" $build $nsp[0].FullName
    if ($LASTEXITCODE) { throw 'Package integrity verification failed' }

    [IO.Directory]::CreateDirectory($verification) | Out-Null
    $null = & $reader -k $keyfile -x "$verification/ncas" $nsp[0].FullName 2>&1
    if ($LASTEXITCODE) { throw 'Could not read packaged content archives' }
    $files = @(Get-ChildItem -LiteralPath "$verification/ncas" -Filter '*.nca' -File | Sort-Object Length -Descending)
    if ($files.Count -ne 3) { throw 'Expected three content archives' }
    Read-Section $files[0] '/0' "$verification/exefs"
    Read-Section $files[0] '/1' "$verification/romfs"
    Read-Section $files[1] '/0' "$verification/control"
    foreach ($entry in Get-ChildItem -LiteralPath $base -Recurse -File | Where-Object FullName -NotMatch '[\\/]logo[\\/]') {
        $subpath = [IO.Path]::GetRelativePath($base, $entry.FullName)
        Assert-FileMatch $entry.FullName (Join-Path $verification $subpath)
    }
    Copy-Item -LiteralPath $nsp[0].FullName -Destination $dest
    Assert-FileMatch $nsp[0].FullName $dest
    $releases = @(Get-ChildItem -LiteralPath (Split-Path -Parent $dest) -File -Filter 'Hub*Video-*.nsp' |
        Where-Object { $_.Name -match '^Hub-?Video-\d+\.\d+\.\d+\.nsp$' } |
        Sort-Object { [version]($_.BaseName -replace '^Hub-?Video-', '') } -Descending)
    if ($releases.Count -ge 3 -and $releases[0].Name -eq [IO.Path]::GetFileName($dest)) {
        Remove-Item -LiteralPath $releases[2].FullName
        Write-Output ('Removed previous-previous package: ' + $releases[2].Name)
    }
    Get-Item -LiteralPath $dest | Select-Object Name,Length
} finally {
    if ([IO.File]::Exists($keyfile)) { [IO.File]::Delete($keyfile) }
}
