# Build the launcher against a local devkitPro tree with the devkitA64 15.2.0 layout.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutDir,
    [string]$Sdk = $env:DEVKITPRO,
    [string]$Zig = "zig",
    [string]$Elf2Nso = "elf2nso",
    [string]$Lld = ""
)
$ErrorActionPreference = "Stop"
$out = (Resolve-Path -LiteralPath $OutDir).Path
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content -LiteralPath "$root/VERSION" -Raw).Trim()
if (!$Sdk) { throw "Pass -Sdk or set DEVKITPRO." }
if (!(Test-Path -LiteralPath "$out/payload.h")) { throw "Run build.py first." }
if (!$Lld) {
    $Lld = Join-Path (rustc --print sysroot) "lib/rustlib/x86_64-pc-windows-msvc/bin/rust-lld.exe"
}
$gcc = "$Sdk/devkitA64/lib/gcc/aarch64-none-elf/15.2.0/pic"
$lib = "$Sdk/devkitA64/aarch64-none-elf/lib/pic"
$env:ZIG_GLOBAL_CACHE_DIR = "$out/zig-cache"
$env:ZIG_LOCAL_CACHE_DIR = "$out/zig-local"
# LLD needs an explicit TLS program header for the libnx thread-local sections.
$ldScript = [IO.File]::ReadAllText("$Sdk/libnx/switch.ld")
if ($ldScript -notmatch 'PT_TLS') {
    $ldScript = $ldScript -replace 'PT_DYNAMIC;', "PT_DYNAMIC;`n    tls PT_TLS FLAGS(4);"
    $ldScript = $ldScript -replace '(?s)(\.(?:tdata|tbss)\s*:\s*\{[^}]*\}\s*:data)', '$1 :tls'
    if ([regex]::Matches($ldScript, ':data :tls').Count -ne 2) { throw "Unexpected switch.ld layout" }
}
[IO.File]::WriteAllText("$out/launcher.ld", $ldScript)
$flags = @('-target', 'aarch64-freestanding-none', '-O2', '-mcpu=cortex_a57',
    '-fPIE', '-fno-stack-protector', '-ffunction-sections', '-fdata-sections',
    '-D__SWITCH__', '-D_DEFAULT_SOURCE', ('-DVERSION="HubVideo-' + $version + '"'),
    "-I$out", "-I$Sdk/libnx/include", '-isystem', "$Sdk/devkitA64/aarch64-none-elf/include")
foreach ($name in 'cache.c', 'main.c') {
    & $Zig cc @flags -c "$root/src/$name" -o "$out/$name.o"
    if ($LASTEXITCODE) { throw "Failed to compile $name" }
}
& $Zig cc -target aarch64-freestanding-none -c "$root/src/trampoline.s" -o "$out/trampoline.s.o"
if ($LASTEXITCODE) { throw "Failed to assemble trampoline" }
$link = @('-flavor', 'gnu', '-m', 'aarch64elf', '-T', "$out/launcher.ld", '-pie',
    '--no-dynamic-linker', '--gc-sections', '-z', 'text', '-z', 'now', '--build-id=sha1',
    '--wrap=exit', '-u', '_start', '-u', 'main', "$gcc/crti.o", "$gcc/crtbegin.o",
    "$out/main.c.o", "$out/cache.c.o", "$out/trampoline.s.o", '--start-group',
    "$Sdk/libnx/lib/libnx.a", "$lib/libc.a", "$lib/libsysbase.a", "$gcc/libgcc.a",
    '--end-group', "$gcc/crtend.o", "$gcc/crtn.o", '-o', "$out/HubVideo.elf")
& $Lld @link
if ($LASTEXITCODE) { throw "Failed to link launcher" }
& $Elf2Nso "$out/HubVideo.elf" "$out/package/exefs/main"
if ($LASTEXITCODE) { throw "Failed to convert launcher" }
