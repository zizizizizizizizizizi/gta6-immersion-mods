<#
.SYNOPSIS
    Safe, SHA-256-verified installer and updater for this GTA VI (1.0.2.1) VISE mod pack.

.DESCRIPTION
    Modular pick-and-choose installer and updater for GTA VI (1.0.2.1) VISE immersion & QoL mods.
    Pick individual mods with -Mods or -Interactive (numbered checklist), or install all of them.
    Verifies SHA-256 hashes before copying, refuses to run while tequila.exe or vodka.exe is open
    (unless -AllowRunning), creates a timestamped backup of any replaced files, preserves existing
    .ini config files by default (unless -ForceConfigs), preserves disabled mods in disabled\, and
    never touches saves, shader cache, custom radio music, runner binaries, or personal Modmee files.

.EXAMPLE
    .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Tequila" -Interactive
.EXAMPLE
    .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Tequila" -DryRun
.EXAMPLE
    .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Tequila" -Mods custom_radio,fair_cops,world_seating
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$InstallRoot,

    [string[]]$Mods = @(),

    [switch]$Interactive,
    [switch]$DryRun,
    [switch]$ForceConfigs,
    [switch]$AllowRunning
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$manifestPath = Join-Path $repoRoot 'manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath)) {
    throw "manifest.json not found next to script: $manifestPath"
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json

# 1. Verify target install looks like a real Tequila or VODKA + VISE install
$tequilaExe = Join-Path $InstallRoot 'bin\tequila.exe'
$vodkaExe = Join-Path $InstallRoot 'bin\vodka.exe'
if ((-not (Test-Path -LiteralPath $tequilaExe)) -and (-not (Test-Path -LiteralPath $vodkaExe))) {
    throw "Neither bin\tequila.exe nor bin\vodka.exe found under InstallRoot '$InstallRoot'. Pass the folder containing bin\tequila.exe or bin\vodka.exe."
}

$viseCore = Join-Path $InstallRoot 'bin\vise_core.dll'
if (-not (Test-Path -LiteralPath $viseCore)) {
    Write-Warning "bin\vise_core.dll not found under '$InstallRoot'. Install VISE v$($manifest.requires.vise_min_version)+ from $($manifest.requires.vise_url) first."
}

# 2. Refuse to modify files while the game is running
if (-not $AllowRunning) {
    $running = @(Get-Process -Name 'tequila', 'vodka' -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        throw "$($running[0].ProcessName).exe is currently running (PID $($running[0].Id)). Close the game before installing or updating mods."
    }
}

# 3. Filter selected mods (supports -Interactive pick-and-choose checklist or -Mods)
$selectedMods = @()
if ($Interactive -and $Mods.Count -eq 0) {
    Write-Host "`nAvailable GTA VI Immersion & QoL Mods (pick any combination):" -ForegroundColor Cyan
    $idx = 1
    foreach ($mod in $manifest.mods) {
        $cat = if ($mod.PSObject.Properties['category'] -and $mod.category) { "[$($mod.category)] " } else { "" }
        $depNote = ""
        if ($mod.PSObject.Properties['requires_prompt_hub'] -and $mod.requires_prompt_hub) {
            $depNote = " (needs VISE PromptHub lib)"
        }
        Write-Host ("  {0,2}. {1}{2} ({3}) v{4}{5}" -f $idx, $cat, $mod.name, $mod.id, $mod.version, $depNote)
        $idx++
    }
    Write-Host ""
    $choice = Read-Host "Enter mod numbers or IDs separated by commas (e.g. 1,5,9), or press Enter for ALL"
    if ([string]::IsNullOrWhiteSpace($choice) -or $choice.Trim().ToLowerInvariant() -eq 'all') {
        $selectedMods = @($manifest.mods)
    } else {
        $picked = @{}
        foreach ($tok in ($choice -split '[,\s]+')) {
            $t = $tok.Trim()
            if (-not $t) { continue }
            $num = 0
            if ([int]::TryParse($t, [ref]$num) -and $num -ge 1 -and $num -le $manifest.mods.Count) {
                $picked[$manifest.mods[$num - 1].id.ToLowerInvariant()] = $true
            } else {
                $picked[$t.ToLowerInvariant()] = $true
            }
        }
        foreach ($mod in $manifest.mods) {
            if ($picked.ContainsKey($mod.id.ToLowerInvariant())) {
                $selectedMods += $mod
            }
        }
        if ($selectedMods.Count -eq 0) {
            throw "No valid mods selected."
        }
    }
} elseif ($Mods.Count -eq 0) {
    $selectedMods = @($manifest.mods)
} else {
    $wanted = @{}
    foreach ($m in $Mods) {
        foreach ($part in ($m -split ',')) {
            $t = $part.Trim()
            if ($t) { $wanted[$t.ToLowerInvariant()] = $true }
        }
    }
    foreach ($mod in $manifest.mods) {
        if ($wanted.ContainsKey($mod.id.ToLowerInvariant())) {
            $selectedMods += $mod
        }
    }
    if ($selectedMods.Count -eq 0) {
        $known = ($manifest.mods | ForEach-Object { $_.id }) -join ', '
        throw "No matching mods found for -Mods. Valid IDs: $known"
    }
}

Write-Host "Pack version: $($manifest.pack_version) (target build $($manifest.target_game_build), requires VISE v$($manifest.requires.vise_min_version)+)"
Write-Host "Install root: $InstallRoot"
if ($DryRun) { Write-Host "Mode: DRY RUN (no files will be modified)" -ForegroundColor Yellow }

# 4. Verify SHA-256 of every source file before touching anything
foreach ($mod in $selectedMods) {
    foreach ($f in $mod.files) {
        $src = Join-Path $repoRoot ($f.pack_rel -replace '/', '\')
        if (-not (Test-Path -LiteralPath $src)) {
            throw "Pack file missing: $src"
        }
        $actual = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actual -ne $f.sha256.ToLowerInvariant()) {
            throw "SHA-256 mismatch for $($f.pack_rel): expected $($f.sha256), got $actual"
        }
    }
}
Write-Host "[OK] SHA-256 verified for all selected pack files." -ForegroundColor Green

# 5. Copy files cleanly with backup + disabled-state & config preservation
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$backupRoot = Join-Path $InstallRoot "mod-pack-backups\$stamp"
$copied = 0
$skipped = 0
$backedUp = 0

foreach ($mod in $selectedMods) {
    Write-Host "`n[$($mod.id)] $($mod.name) v$($mod.version)" -ForegroundColor Cyan
    foreach ($f in $mod.files) {
        $src = Join-Path $repoRoot ($f.pack_rel -replace '/', '\')
        $relWin = ($f.install_rel -replace '/', '\')
        $dst = Join-Path $InstallRoot $relWin

        # If a main plugin (.asi) or script (.luau) is currently in disabled\, update it in disabled\
        if (($f.kind -eq 'binary' -and $relWin -like 'bin\plugins\*.asi') -or ($f.kind -eq 'script' -and $relWin -like 'bin\scripts\*.luau')) {
            $parentDir = Split-Path -Parent $dst
            $leaf = Split-Path -Leaf $dst
            $disabledDst = Join-Path (Join-Path $parentDir 'disabled') $leaf
            if ((-not (Test-Path -LiteralPath $dst)) -and (Test-Path -LiteralPath $disabledDst)) {
                $dst = $disabledDst
                Write-Host "  (preserving disabled state -> $disabledDst)" -ForegroundColor DarkGray
            }
        }

        # Preserve existing user .ini configs unless -ForceConfigs
        if ($f.preserve_if_exists -and (Test-Path -LiteralPath $dst) -and (-not $ForceConfigs)) {
            Write-Host "  [KEEP] $relWin (existing config preserved; pass -ForceConfigs to overwrite)"
            $skipped++
            continue
        }

        # Skip if destination already matches exact SHA-256
        if (Test-Path -LiteralPath $dst) {
            $dstHash = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($dstHash -eq $f.sha256.ToLowerInvariant()) {
                Write-Host "  [SAME] $relWin (already up to date)"
                $skipped++
                continue
            }
            if (-not $DryRun) {
                $bakDst = Join-Path $backupRoot $relWin
                $bakParent = Split-Path -Parent $bakDst
                New-Item -ItemType Directory -Force -Path $bakParent | Out-Null
                Copy-Item -LiteralPath $dst -Destination $bakDst -Force
                $backedUp++
            }
        }

        if ($DryRun) {
            Write-Host "  [DRY-RUN] would install $relWin"
        } else {
            $dstParent = Split-Path -Parent $dst
            New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
            Copy-Item -LiteralPath $src -Destination $dst -Force
            Write-Host "  [OK] $relWin"
        }
        $copied++
    }
}

Write-Host "`nDone. Installed/updated: $copied, unchanged/kept: $skipped, backed up: $backedUp." -ForegroundColor Green
if ($backedUp -gt 0 -and -not $DryRun) {
    Write-Host "Previous files backed up to: $backupRoot"
}

# 6. Post-install helpers for PromptHub libs, synergies, and Custom Radio empty station folders
$selectedIds = @($selectedMods | ForEach-Object { $_.id.ToLowerInvariant() })
$needsPromptHub = ($selectedIds -contains 'gym_showers') -or ($selectedIds -contains 'world_seating') -or ($selectedIds -contains 'motel_sleep')
if ($needsPromptHub) {
    $promptHub = Join-Path $InstallRoot 'bin\scripts\lib\prompt_hub.luau'
    if (-not (Test-Path -LiteralPath $promptHub)) {
        Write-Warning "PromptHub library not found at '$promptHub'. Copy scripts\lib\prompt_hub.luau and prompt_helpers.luau from the VISE v0.9.0+ runner bundle into bin\scripts\lib\ so gym_showers, world_seating, and motel_sleep can load."
    }
}
if (($selectedIds -contains 'gym_showers') -and -not ($selectedIds -contains 'shower_cam_unlock')) {
    Write-Host "[TIP] gym_showers works great with shower_cam_unlock (360-degree camera in gym showers)." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'motel_sleep') -and -not ($selectedIds -contains 'sleep_rest_bridge')) {
    Write-Host "[TIP] Add sleep_rest_bridge alongside motel_sleep for true upstream Story Vitals tiredness reset & Well-Rested wake-up buff for both protagonists." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'sleep_rest_bridge') -and -not ($selectedIds -contains 'motel_sleep')) {
    Write-Host "[TIP] sleep_rest_bridge is the Story Vitals bridge for motel_sleep — install motel_sleep as well to unlock motels, campers, couches, and car naps." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'motel_sleep') -and -not ($selectedIds -contains 'world_seating')) {
    Write-Host "[TIP] motel_sleep works standalone; add world_seating if you also want 8h naps on benches and chairs." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'fair_cops') -and -not ($selectedIds -contains 'innocent_bystander')) {
    Write-Host "[TIP] fair_cops pairs well with innocent_bystander (stops unfair blame on you while cops go after NPC aggressors)." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'good_samaritans') -and -not ($selectedIds -contains 'innocent_bystander')) {
    Write-Host "[TIP] good_samaritans pairs well with innocent_bystander (shares pre-hit self-defense state so defending yourself stays clean)." -ForegroundColor DarkCyan
}
if (($selectedIds -contains 'criminal_profile_rework') -and -not ($selectedIds -contains 'innocent_bystander')) {
    Write-Host "[TIP] criminal_profile_rework pairs well with innocent_bystander (suppresses profile penalties during verified self-defense & Good Samaritan defense)." -ForegroundColor DarkCyan
}

if ($selectedIds -contains 'custom_radio') {
    $stationSlugs = @(
        'afrobank_fm', 'back_country_radio', 'circoloco_records_radio', 'cocoteo_fm',
        'custom', 'dirty_south_classics', 'emotion_98_3', 'flash_fm',
        'gloriana_blues_radio', 'honey_fm', 'kaleidoscope_fm', 'leonida_jazz_radio',
        'radio_la_ola', 'radio_on_u', 'stockyard_fm', 'symphony_fm',
        'the_chamber', 'the_vault_radio', 'the_wipe', 'thrillbilly_mud_club',
        'v_rock', 'vcrr', 'vice_city_fm', 'wktt', 'worldwide_fm'
    )
    $stationsRoot = Join-Path $InstallRoot 'vise-mods\custom-radio\stations'
    $createdDirs = 0
    foreach ($slug in $stationSlugs) {
        $dir = Join-Path $stationsRoot $slug
        if (-not (Test-Path -LiteralPath $dir)) {
            if (-not $DryRun) {
                New-Item -ItemType Directory -Force -Path $dir | Out-Null
            }
            $createdDirs++
        }
    }
    if ($createdDirs -gt 0) {
        $verb = if ($DryRun) { 'would create' } else { 'created' }
        Write-Host "[OK] Custom Radio: $verb $createdDirs empty station folder(s) under vise-mods\custom-radio\stations\ (existing audio untouched)." -ForegroundColor Cyan
    }
}
