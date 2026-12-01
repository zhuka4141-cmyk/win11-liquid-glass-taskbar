[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputPath,
    [Parameter(Mandatory)][string]$RustArchive
)

$ErrorActionPreference = 'Stop'
$archive = (Get-Item -LiteralPath $RustArchive -ErrorAction Stop)
if ($archive.PSIsContainer -or $archive.Name -cne 'libliquid_glass_core.a') { throw 'Expected the x64 GNU Rust archive libliquid_glass_core.a.' }
$archivePath = $archive.FullName.Replace('\', '/')
# Windhawk's @compilerOptions parser accepts a quoted argument, and -Xlinker
# bypasses the clang driver's -x c++ flag for this archive.
if ($archivePath -match '["\r\n]') { throw 'Unsupported Rust archive path.' }
$root = [IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\') + '\'
$seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

# Windhawk supplies its compiler's headers but not this project's local
# headers. Inline quoted project headers once; preserve system includes.
function Expand-Source([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if (!$full.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Local include leaves the source directory: $full"
    }
    if (!$seen.Add($full)) { return '' }
    # Produce the same bytes from a Git checkout or a downloaded archive.
    $text = [IO.File]::ReadAllText($full).Replace("`r`n", "`n") -replace '(?m)^\s*#pragma once[ \t]*\n', ''
    $folder = [IO.Path]::GetDirectoryName($full)
    [regex]::Replace($text, '(?m)^[ \t]*#include "([^"\r\n]+)"[ \t]*\r?$', {
        param($match)
        Expand-Source (Join-Path $folder $match.Groups[1].Value)
    })
}

$singleFile = Expand-Source (Join-Path $root 'dynamic-glass-taskbar.cpp')
$metadata = [regex]::new('(?m)^// @compilerOptions [^\n]+$')
if ($metadata.Matches($singleFile).Count -ne 1) { throw 'Unexpected Windhawk compiler metadata.' }
$singleFile = $metadata.Replace($singleFile, {
    param($match)
    $match.Value + ' -Xlinker "' + $archivePath + '" -lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp'
})
# Never overwrite the committed v0.7.2 fallback source.
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ($destination -eq (Join-Path $root 'dynamic-glass-taskbar.wh.cpp')) {
    throw 'Choose a different destination; dynamic-glass-taskbar.wh.cpp is the v0.7.2 rollback source.'
}
[IO.File]::WriteAllText($destination, $singleFile, [Text.UTF8Encoding]::new($false))
