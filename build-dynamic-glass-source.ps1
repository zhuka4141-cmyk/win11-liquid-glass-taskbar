[CmdletBinding()]
param([string]$OutputPath)

$ErrorActionPreference = 'Stop'
if (!$OutputPath) { $OutputPath = Join-Path $PSScriptRoot 'dynamic-glass-taskbar.wh.cpp' }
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
[IO.File]::WriteAllText([IO.Path]::GetFullPath($OutputPath), $singleFile, [Text.UTF8Encoding]::new($false))
