# Build the installable x64 package from source; does not install Windhawk.
[CmdletBinding()]
param([string]$OutputDirectory)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$OutputDirectory) { $OutputDirectory = Join-Path $root 'dist' }
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$version = '0.8.0'
$name = "win11-liquid-glass-taskbar-v$version-x64"
$zip = Join-Path $output "$name.zip"
if (Test-Path -LiteralPath $zip) { throw "Will not overwrite existing ZIP: $zip" }
$cargo = (Get-Command cargo.exe -CommandType Application -ErrorAction Stop).Source
$target = 'x86_64-pc-windows-gnu'
$toolchain = '+1.91.1-x86_64-pc-windows-gnu'
$archiveName = 'libliquid_glass_core.a'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("liquid-glass-release-" + [guid]::NewGuid().ToString('N'))
$build = Join-Path $scratch 'build'
$stage = Join-Path $scratch 'package'
$artifacts = Join-Path $stage 'artifacts'
$scratchZip = Join-Path $scratch 'release.zip'
$null = New-Item -ItemType Directory -Path $artifacts

Push-Location -LiteralPath (Join-Path $root 'rust-core')
try {
    & $cargo $toolchain test --locked --offline --target $target --target-dir $build
    if ($LASTEXITCODE -ne 0) { throw "Rust tests failed (exit $LASTEXITCODE)." }
    & $cargo $toolchain build --locked --offline --release --target $target --target-dir $build
    if ($LASTEXITCODE -ne 0) { throw "Rust build failed (exit $LASTEXITCODE)." }
} finally { Pop-Location }

$rustup = (Get-Command rustup.exe -CommandType Application -ErrorAction Stop).Source
$rustc = & $rustup which --toolchain ($toolchain.TrimStart('+')) rustc
if ($LASTEXITCODE -ne 0 -or !$rustc) { throw 'Could not locate the pinned Rust distribution.' }
$toolRoot = Split-Path -Parent (Split-Path -Parent $rustc)
$copyright = Join-Path $toolRoot 'share/doc/rust/COPYRIGHT-library.html'
[IO.File]::Copy($copyright, (Join-Path $artifacts 'RUST-LIBRARY-COPYRIGHT.html'), $false)
$built = Join-Path $build "$target/release/$archiveName"
$archive = Join-Path $artifacts $archiveName
[IO.File]::Copy($built, $archive, $false)
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
$manifest = [ordered]@{ version = $version; target = $target; rust = '1.91.1'; archive = $archiveName; sha256 = $hash }
[IO.File]::WriteAllText((Join-Path $artifacts 'rust-core.json'), ($manifest | ConvertTo-Json) + "`n", [Text.UTF8Encoding]::new($false))

# Use explicit file lists so build worktrees, private notes and local artifacts
# cannot accidentally be included. The C++ split sources are needed to prepare
# a Windhawk source file containing the destination machine's archive path.
$files = @(
    'AGENTS.md', 'LICENSE', 'NOTICE.md', 'README.md', 'build-dynamic-glass-source.ps1',
    'dynamic-glass-taskbar.cpp', 'dynamic-glass-rust.h', 'dynamic-glass-music-source.h',
    'dynamic-glass-music-view.h', 'dynamic-glass-title-fade.h', 'dynamic-glass-taskbar.wh.cpp',
    'dynamic-glass-animation.h', 'dynamic-glass-music-layout.h', 'music-card/lrc.h',
    'dynamic-glass-taskbar.test.cpp', 'dynamic-glass-music.test.cpp', 'dynamic-glass-rust.test.cpp',
    'presets/taskbar-windowglass.json', 'presets/flyout-windowglass.json',
    'scripts/Build-Release.ps1', 'scripts/Install.ps1',
    'rust-core/Cargo.toml', 'rust-core/Cargo.lock', 'rust-core/rust-toolchain.toml',
    'rust-core/src/lib.rs', 'rust-core/src/ffi.rs', 'rust-core/src/geometry.rs',
    'rust-core/src/lrc.rs', 'rust-core/src/media.rs'
)
foreach ($file in $files) {
    $destination = Join-Path $stage $file
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
    [IO.File]::Copy((Join-Path $root $file), $destination, $false)
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $scratchZip, [IO.Compression.CompressionLevel]::Optimal, $false)
$null = [IO.Directory]::CreateDirectory($output)
[IO.File]::Copy($scratchZip, $zip, $false)
Get-FileHash -LiteralPath $zip -Algorithm SHA256 | Format-List
# Scratch lives under the OS temp directory rather than in the source checkout;
# keep it for link diagnostics and leave the user's source/output untouched.
Write-Output "Build scratch: $scratch"
