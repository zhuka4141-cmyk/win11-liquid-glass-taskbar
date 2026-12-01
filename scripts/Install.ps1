# Inspect is read-only. Install is for a fresh, dedicated Windhawk setup only.
[CmdletBinding(SupportsShouldProcess)]
param(
    [ValidateSet('Inspect','StageDisabled','Install')][string]$Mode = 'Inspect',
    [string]$WindhawkRoot = (Join-Path $env:ProgramFiles 'Windhawk'),
    [switch]$Legacy
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$versionExpected = if ($Legacy) { '0.7.2' } else { '0.8.0' }
$source = if ($Legacy) { Join-Path $root 'dynamic-glass-taskbar.wh.cpp' } else { Join-Path $root 'dynamic-glass-taskbar.cpp' }
$generator = Join-Path $root 'build-dynamic-glass-source.ps1'
$archiveName = 'libliquid_glass_core.a'
$builtArchive = Join-Path $root "artifacts/$archiveName"
$manifestPath = Join-Path $root 'artifacts/rust-core.json'
function Get-ArchiveHash([string]$Path) {
    # The PS 5.1 Get-FileHash internally calls a provider operation suppressed
    # by -WhatIf. Hash this explicitly read-only file stream instead.
    $stream = [IO.File]::OpenRead($Path)
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        try { [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose() }
    } finally { $stream.Dispose() }
}
$rustArtifactStatus = 'Not used (legacy C++ mode)'
$archiveHash = $null
if (!$Legacy) {
    $rustArtifactStatus = 'Missing (use the x64 install ZIP or run Build-Release.ps1)'
    if ((Test-Path -LiteralPath $manifestPath -PathType Leaf) -and (Test-Path -LiteralPath $builtArchive -PathType Leaf)) {
        $rustArtifactStatus = 'Invalid manifest or archive checksum mismatch'
        try {
            $manifest = [IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
            if ($manifest.version -ceq $versionExpected -and $manifest.target -ceq 'x86_64-pc-windows-gnu' -and
                $manifest.rust -ceq '1.91.1' -and $manifest.archive -ceq $archiveName -and
                $manifest.sha256 -match '^[0-9a-fA-F]{64}$') {
                $hash = Get-ArchiveHash $builtArchive
                if ($hash -eq $manifest.sha256) {
                    $archiveHash = $hash
                    $rustArtifactStatus = 'x64 archive checksum verified'
                }
            }
        } catch { $rustArtifactStatus = 'Invalid or unreadable Rust artifact' }
    }
}
$stylerPreset = Join-Path $root 'presets/taskbar-windowglass.json'
$flyoutPreset = Join-Path $root 'presets/flyout-windowglass.json'
$WindhawkRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WindhawkRoot)

function Assert-NotRedirected([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    while ($null -ne $item) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Windhawk path is redirected: $($item.FullName)"
        }
        $item = if ($item.PSIsContainer) { $item.Parent } else { $item.Directory }
    }
}

$ini = Join-Path $WindhawkRoot 'windhawk.ini'
if (!(Test-Path -LiteralPath $ini -PathType Leaf)) { throw 'Windhawk configuration not found. See README.' }
$inStorage = $false
$storageSections = 0
$storage = @{}
foreach ($line in [IO.File]::ReadAllLines($ini)) {
    if ($line.IndexOf([char]0) -ge 0) { throw 'Unsupported encoding in windhawk.ini.' }
    if ($line -match '^[ \t]*\[([^\]]+)\][ \t]*$') {
        $inStorage = $Matches[1] -eq 'Storage'
        if ($inStorage) { $storageSections++ }
    } elseif ($line.TrimStart().StartsWith('[')) {
        throw 'Unsupported section header in windhawk.ini.'
    } elseif ($inStorage -and $line -match '^[ \t]*(Portable|AppDataPath|CompilerPath|EnginePath)[ \t]*=[ \t]*(.*?)[ \t]*$') {
        $key = $Matches[1]
        if ($storage.ContainsKey($key)) { throw "Duplicate [Storage] entry: $key" }
        $storage[$key] = $Matches[2]
    }
}
# Recognize the documented standard layouts rather than guessing how Windhawk
# resolves a custom path. This also lets us protect source-only local drafts.
if ($storageSections -ne 1) { throw 'Unsupported Windhawk storage layout; use the Windhawk GUI.' }
if ($storage.Portable -eq '1' -and $storage.AppDataPath -eq 'AppData') {
    $appData = Join-Path $WindhawkRoot 'AppData'
} elseif ($storage.Portable -eq '0' -and $storage.AppDataPath -eq '%ProgramData%\Windhawk') {
    $commonData = [Environment]::ExpandEnvironmentVariables('%ProgramData%')
    if ($commonData -eq '%ProgramData%') { $commonData = [Environment]::GetFolderPath('CommonApplicationData') }
    if (!$commonData -or ![IO.Path]::IsPathRooted($commonData)) { throw 'Could not resolve ProgramData.' }
    $appData = Join-Path $commonData 'Windhawk'
} else { throw 'Unsupported Windhawk AppDataPath; use the Windhawk GUI.' }

if ($Mode -eq 'StageDisabled') {
    $liveRoot = Join-Path $env:ProgramFiles 'Windhawk'
    if (!$PSBoundParameters.ContainsKey('WindhawkRoot') -or $WindhawkRoot.TrimEnd('\','/') -eq $liveRoot -or
        $storage.Portable -ne '1' -or $storage.CompilerPath -ne 'Compiler' -or $storage.EnginePath -ne 'Engine\2.0.0') {
        throw 'StageDisabled requires a separate portable Windhawk root with default relative storage and tools paths.'
    }
    Assert-NotRedirected $ini
    Assert-NotRedirected (Join-Path $WindhawkRoot 'Compiler')
    Assert-NotRedirected (Join-Path $WindhawkRoot 'Engine\2.0.0')
    if (Test-Path -LiteralPath $appData) {
        Assert-NotRedirected $appData
        if (!(Test-Path -LiteralPath $appData -PathType Container)) { throw 'Portable AppData must be a directory.' }
        $pending = [Collections.Generic.Stack[string]]::new()
        $pending.Push($appData)
        while ($pending.Count) {
            foreach ($item in (Get-ChildItem -LiteralPath $pending.Pop() -Force)) {
                if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                    throw "Portable AppData is redirected: $($item.FullName)"
                }
                if ($item.PSIsContainer) { $pending.Push($item.FullName) }
            }
        }
    }
}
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
$versionPattern = '(?m)^//[ \t]+@version[ \t]+' + [regex]::Escape($versionExpected) + '[ \t]*\r?$'
if ($meta -notmatch '(?m)^//[ \t]+@id[ \t]+dynamic-glass-taskbar[ \t]*\r?$' -or $meta -notmatch $versionPattern) {
    throw 'Unexpected local source header.'
}
foreach ($path in $stylerPreset,$flyoutPreset) { $null = [IO.File]::ReadAllText($path) | ConvertFrom-Json }
$win = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
function Get-NativeArchitecture {
    # Ignore inherited WhatIf only for this read-only CIM query and module import.
    $WhatIfPreference = $false
    (Get-CimInstance Win32_Processor | Select-Object -First 1).Architecture
}
$arch = Get-NativeArchitecture
# `mod list` in this beta syncs and can write the user profile. Use individual
# configuration queries and fail closed on every result other than not-installed.
$overlap = @()
if ($version -match '^windhawk-cli 2\.0\.0-beta\.1$') {
    $overlap = @(foreach ($id in $local,$styler,$flyout,'dynamic-glass-taskbar','external@dynamic-glass-taskbar') {
        $response = & $cli --app-root $WindhawkRoot mod config get $id --json
        $code = $LASTEXITCODE
        $result = $response | ConvertFrom-Json
        if ($code -eq 0 -and $result.schemaVersion -eq 1 -and $result.success -eq $true -and
            $result.data.id -ceq $id -and $null -ne $result.data.config) {
            [pscustomobject]@{ id = $id; version = $result.data.config.version }
        } elseif (!($code -eq 4 -and $result.schemaVersion -eq 1 -and $result.success -eq $false -and
                     $result.error.code -ceq 'MOD_NOT_INSTALLED')) {
            throw "Could not verify Windhawk mod $id; nothing installed (CLI exit $code)."
        } elseif ((Test-Path -LiteralPath (Join-Path $appData "ModsSource/$id.wh.cpp")) -or
                  ($storage.Portable -eq '1' -and (Test-Path -LiteralPath (Join-Path $appData "Engine/Mods/$id.ini")))) {
            [pscustomobject]@{ id = $id; version = '(existing source or configuration)' }
        }
    })
}
$overlapStatus = if ($version -match '^windhawk-cli 2\.0\.0-beta\.1$') {
    ($overlap | ForEach-Object { "$($_.id) $($_.version)" }) -join '; '
} else { 'Unknown (requires Windhawk 2.0.0-beta.1 for read-only config checks)' }
$compiler = Join-Path $WindhawkRoot 'Compiler/bin/clang++.exe'
[pscustomobject]@{
    OS = "$($win.DisplayVersion) $($win.CurrentBuildNumber).$($win.UBR)"
    X64 = $arch -eq 9
    Windhawk = $version
    DefaultCompilerPresent = $storage.CompilerPath -eq 'Compiler' -and (Test-Path -LiteralPath $compiler -PathType Leaf)
    ProjectModVersion = $versionExpected
    RustArtifact = $rustArtifactStatus
    AffectedModsAlreadyInstalled = $overlapStatus
} | Format-List
if ($Mode -eq 'Inspect') { return }
if ($arch -ne 9 -or $win.CurrentBuildNumber -ne '26200') { throw 'Automated install is gated to x64 build 26200. Read compatibility notes before using the GUI on other builds.' }
if ($version -notmatch '^windhawk-cli 2\.0\.0-beta\.1$') { throw 'This installer uses the tested Windhawk 2.0.0-beta.1 CLI.' }
if ($storage.CompilerPath -ne 'Compiler' -or !(Test-Path -LiteralPath $compiler -PathType Leaf)) {
    throw 'Install Windhawk Development Tools in the default layout or use the GUI instructions.'
}
if ($overlap.Count) { throw 'One or more target mods already exist. Nothing changed; use the existing-install instructions in README.' }
if (!$Legacy -and !$archiveHash) { throw "$rustArtifactStatus. Nothing changed." }
if ($Mode -eq 'Install') {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $admin = [Security.Principal.WindowsPrincipal]::new($identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (!$admin) { throw 'Run Install in Administrator PowerShell.' }
}
if (!$PSCmdlet.ShouldProcess($WindhawkRoot, "Stage three taskbar mods with pinned versions (mode: $Mode)")) { return }
if (!$Legacy) {
    # The generated Windhawk source records a destination-PC path. Keep it
    # stable after the ZIP is removed, so Windhawk can also recompile later.
    # This is a compiler input, never a runtime DLL search directory.
    $archiveDir = $WindhawkRoot
    foreach ($component in 'LiquidGlassTaskbar',$versionExpected,$archiveHash) {
        $archiveDir = Join-Path $archiveDir $component
        if (!(Test-Path -LiteralPath $archiveDir)) { $null = [IO.Directory]::CreateDirectory($archiveDir) }
        Assert-NotRedirected $archiveDir
    }
    $stagedArchive = Join-Path $archiveDir $archiveName
    if (!(Test-Path -LiteralPath $stagedArchive)) { [IO.File]::Copy($builtArchive, $stagedArchive, $false) }
    Assert-NotRedirected $stagedArchive
    if ((Get-FileHash -LiteralPath $stagedArchive -Algorithm SHA256).Hash -ne $archiveHash) {
        throw "Staged archive checksum mismatch; will not compile: $stagedArchive"
    }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("liquid-glass-source-" + [guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $scratch
    $source = Join-Path $scratch 'dynamic-glass-taskbar-rust.wh.cpp'
    & $generator -OutputPath $source -RustArchive $stagedArchive
}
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
