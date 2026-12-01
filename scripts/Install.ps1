# Inspect is read-only. Install is for a fresh, dedicated Windhawk setup only.
[CmdletBinding(SupportsShouldProcess)]
param(
    [ValidateSet('Inspect','StageDisabled','Install')][string]$Mode = 'Inspect',
    [string]$WindhawkRoot = (Join-Path $env:ProgramFiles 'Windhawk')
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'dynamic-glass-taskbar.wh.cpp'
$stylerPreset = Join-Path $root 'presets/taskbar-windowglass.json'
$flyoutPreset = Join-Path $root 'presets/flyout-windowglass.json'
$cli = Join-Path $WindhawkRoot 'windhawk-cli.exe'
if (!(Test-Path -LiteralPath $cli -PathType Leaf)) { throw 'Windhawk CLI not found. See README for the GUI or install Windhawk 2.0.0-beta.1 with Development Tools.' }
function Invoke-Wh {
    & $cli --app-root $WindhawkRoot @args
    if ($LASTEXITCODE -ne 0) { throw "Windhawk exit $LASTEXITCODE ($($args -join ' '))." }
}
$version = Invoke-Wh --version
$local = 'local@dynamic-glass-taskbar'
$styler = 'windows-11-taskbar-styler'
$flyout = 'shell-flyout-positions'
$meta = [IO.File]::ReadAllText($source)
if ($meta -notmatch '(?m)^//\s+@id\s+dynamic-glass-taskbar\s*$' -or $meta -notmatch '(?m)^//\s+@version\s+0\.7\.2\s*$') { throw 'Unexpected local source header.' }
foreach ($path in $stylerPreset,$flyoutPreset) { $null = [IO.File]::ReadAllText($path) | ConvertFrom-Json }
$win = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$arch = (Get-CimInstance Win32_Processor | Select-Object -First 1).Architecture
$mods = (Invoke-Wh mod list --json | ConvertFrom-Json).data.mods
$overlap = @($mods | Where-Object { $_.id -in $local,$styler,$flyout,'dynamic-glass-taskbar','external@dynamic-glass-taskbar' })
$compiler = Join-Path $WindhawkRoot 'Compiler/bin/clang++.exe'
[pscustomobject]@{
    OS = "$($win.DisplayVersion) $($win.CurrentBuildNumber).$($win.UBR)"
    X64 = $arch -eq 9
    Windhawk = $version
    DefaultCompilerPresent = Test-Path -LiteralPath $compiler -PathType Leaf
    AffectedModsAlreadyInstalled = (($overlap | ForEach-Object { "$($_.id) $($_.version)" }) -join '; ')
} | Format-List
if ($Mode -eq 'Inspect') { return }
if ($arch -ne 9 -or $win.CurrentBuildNumber -ne '26200') { throw 'Automated install is gated to x64 build 26200. Read compatibility notes before using the GUI on other builds.' }
if ($version -notmatch '2\.0\.0-beta\.1$') { throw 'This installer uses the tested Windhawk 2.0.0-beta.1 CLI.' }
if (!(Test-Path -LiteralPath $compiler -PathType Leaf)) { throw 'Install Windhawk Development Tools in the default layout or use the GUI instructions.' }
if ($overlap.Count) { throw 'One or more target mods already exist. Nothing changed; use the existing-install instructions in README.' }
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$admin = [Security.Principal.WindowsPrincipal]::new($identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (!$admin) {
    $ini = Join-Path $WindhawkRoot 'windhawk.ini'
    $portable = (Test-Path -LiteralPath $ini -PathType Leaf) -and ([IO.File]::ReadAllText($ini) -match '(?m)^\s*Portable\s*=\s*1\s*$')
    if ($Mode -ne 'StageDisabled' -or !$portable) { throw 'Run in Administrator PowerShell. Only disabled staging in a portable root can run without elevation.' }
}
if (!$PSCmdlet.ShouldProcess($WindhawkRoot, "Stage three taskbar mods with pinned versions (mode: $Mode)")) { return }
Invoke-Wh mod install $local --file $source --disabled
Invoke-Wh mod install $styler 1.11.2 --disabled
Invoke-Wh mod install $flyout 1.3.1 --disabled
Invoke-Wh mod settings write $styler $stylerPreset --dry-run
Invoke-Wh mod settings write $flyout $flyoutPreset --dry-run
Invoke-Wh mod settings write $styler $stylerPreset
Invoke-Wh mod settings write $flyout $flyoutPreset
if ($Mode -eq 'StageDisabled') { Invoke-Wh mod list; return }
try {
    Invoke-Wh mod enable $styler
    Invoke-Wh mod enable $flyout
    Invoke-Wh mod enable $local
} catch {
    $failure = $_
    foreach ($id in $local,$flyout,$styler) { try { Invoke-Wh mod disable $id } catch { Write-Warning $_ } }
    throw $failure
}
Invoke-Wh mod list
