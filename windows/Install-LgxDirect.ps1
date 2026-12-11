<#
.SYNOPSIS
  Install or update the Logos Blockchain node + UI (Unofficial Windows build) by unpacking the
  .lgx files straight into a Basecamp user directory. Works on Logos Basecamp 0.4.2 too.

.DESCRIPTION
  Since Basecamp 0.4.2 (Windows: 0.4.2-rc.1, 10.12.2026) a package whose name is in Logos's
  catalogue installs through Package Manager only if Logos signed it. blockchain_module and
  blockchain_ui are such names, and this unofficial build is signed with the maintainer's key,
  so "Install Local Package", "Upgrade" and "Reinstall" in Package Manager refuse it there.

  Basecamp 0.4.2 checks that rule only when a package is installed through its install dialog.
  A package already in the user directory is loaded as before. This script writes the same
  layout that Basecamp's own "Install Local Package" and the one-click installer write:
    <UserDir>\modules\blockchain_module   and   <UserDir>\plugins\blockchain_ui
  (variant files on top, plus manifest.json, manifest.sig, assets, "variant", ".lgpm-source").
  The previous copies are moved to <UserDir>\backups (nothing is deleted).

  Package names stay blockchain_module / blockchain_ui on purpose: other apps depend on
  blockchain_module by that name, the UI calls the module by that name, and the node's data
  lives under that name.

  It never reads or changes the node folder (config, keystore, chain), and adds nothing to
  Basecamp's trusted-publisher list. Quit Basecamp before running it.

.PARAMETER UserDir    Basecamp user directory (the one holding modules\ and plugins\).
.PARAMETER ModuleLgx  Path to blockchain_module-...-windows-x86_64.lgx (optional if only the UI changes).
.PARAMETER UiLgx      Path to blockchain_ui-...-windows-x86_64.lgx (optional if only the module changes).
.PARAMETER Sha256     Optional expected SHA-256 of each given .lgx, as Name=hex (repeatable), e.g.
                      -Sha256 blockchain_module=ab12...,blockchain_ui=cd34...
.PARAMETER DryRun     Check and unpack into a temp folder only; change nothing.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$UserDir,
  [string]$ModuleLgx = '',
  [string]$UiLgx = '',
  [string[]]$Sha256 = @(),
  [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

function Step([string]$s) { Write-Host ("==> " + $s) -ForegroundColor Cyan }
function Info([string]$s) { Write-Host ("    " + $s) }
function Fail([string]$s, [int]$code) { Write-Host ("ERROR: " + $s) -ForegroundColor Red; exit $code }
function Sha([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() }

$Kinds = @{ blockchain_module = 'modules'; blockchain_ui = 'plugins' }
$UserDir = [IO.Path]::GetFullPath($UserDir.TrimEnd('\', '/'))

$want = @{}
foreach ($s in ($Sha256 -join ',').Split(',')) {
  if (-not $s) { continue }
  $k, $v = $s.Split('=', 2)
  if (-not $v -or -not $Kinds.ContainsKey($k.Trim())) { Fail "bad -Sha256 entry '$s' (use blockchain_module=<hex> or blockchain_ui=<hex>)" 2 }
  $want[$k.Trim()] = $v.Trim().ToLower()
}

$todo = @()
if ($ModuleLgx) { $todo += @{ Name = 'blockchain_module'; File = [IO.Path]::GetFullPath($ModuleLgx) } }
if ($UiLgx)     { $todo += @{ Name = 'blockchain_ui';     File = [IO.Path]::GetFullPath($UiLgx) } }
if ($todo.Count -eq 0) { Fail 'Give -ModuleLgx and/or -UiLgx.' 2 }

$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
if (-not (Test-Path -LiteralPath $tar)) { Fail 'tar.exe is missing (Windows 10 1803 or newer is required).' 2 }

# ---- refuse while a Basecamp runs with this user directory ----
if (-not $DryRun) {
  $running = @(Get-CimInstance Win32_Process -Filter "Name='LogosBasecamp.exe'" -ErrorAction SilentlyContinue |
    Where-Object { $_.CommandLine -and ($_.CommandLine -replace '/', '\').ToLower().Contains($UserDir.ToLower()) })
  if ($running.Count -gt 0) { Fail 'Basecamp is running with this user directory. Quit it (right-click the Basecamp icon next to the clock -> Quit) and run this again.' 5 }
  if (@(Get-Process -Name LogosBasecamp -ErrorAction SilentlyContinue).Count -gt 0) {
    Info 'Note: a LogosBasecamp process is running; make sure it is not the one that uses this user directory.'
  }
}

Step ("Unpack$(if ($DryRun) { ' (dry run)' })")
$work = Join-Path $env:TEMP ('logos-blockchain-direct-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Force -Path $work | Out-Null
foreach ($p in $todo) {
  if (-not (Test-Path -LiteralPath $p.File)) { Fail ("not found: " + $p.File) 3 }
  $h = Sha $p.File
  if ($want.ContainsKey($p.Name) -and $want[$p.Name] -ne $h) { Fail ("{0}: sha256 mismatch (got {1})" -f $p.Name, $h) 3 }
  $x = Join-Path $work $p.Name
  New-Item -ItemType Directory -Force -Path $x | Out-Null
  & $tar -xzf $p.File -C $x
  if ($LASTEXITCODE -ne 0) { Fail ("could not unpack " + $p.File) 6 }
  $m = Get-Content -LiteralPath (Join-Path $x 'manifest.json') -Raw | ConvertFrom-Json
  if ($m.name -ne $p.Name) { Fail ("{0}: manifest names {1}, expected {2}" -f $p.File, $m.name, $p.Name) 6 }
  $variant = Join-Path $x 'variants\windows-x86_64'
  if (-not (Test-Path -LiteralPath $variant)) { Fail ("{0} has no windows-x86_64 variant" -f $p.File) 6 }
  $out = Join-Path $work ($p.Name + '.installed')
  New-Item -ItemType Directory -Force -Path $out | Out-Null
  Copy-Item -Path (Join-Path $variant '*') -Destination $out -Recurse -Force
  Copy-Item -LiteralPath (Join-Path $x 'manifest.json'), (Join-Path $x 'manifest.sig') -Destination $out -Force
  if (Test-Path -LiteralPath (Join-Path $x 'assets')) { Copy-Item -LiteralPath (Join-Path $x 'assets') -Destination $out -Recurse -Force }
  Set-Content -LiteralPath (Join-Path $out 'variant') -Value 'windows-x86_64' -NoNewline -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $out '.lgpm-source') -Value ('file:///' + ($p.File -replace '\\', '/')) -NoNewline -Encoding ASCII
  $p.Staged = $out
  Info ("{0} {1} unpacked (sha256 {2}...)" -f $m.name, $m.version, $h.Substring(0, 12))
}

if ($DryRun) {
  Step 'Dry run: nothing was changed'
  foreach ($p in $todo) { Info ("would install {0} -> {1}" -f $p.Name, (Join-Path (Join-Path $UserDir $Kinds[$p.Name]) $p.Name)) }
  exit 0
}

Step 'Install'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
foreach ($p in $todo) {
  $dest = Join-Path (Join-Path $UserDir $Kinds[$p.Name]) $p.Name
  New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
  if (Test-Path -LiteralPath $dest) {
    # Outside modules\ and plugins\: Basecamp would load a copy left in there.
    $bak = Join-Path $UserDir ("backups\{0}-{1}" -f $p.Name, $stamp)
    New-Item -ItemType Directory -Force -Path (Split-Path $bak) | Out-Null
    Move-Item -LiteralPath $dest -Destination $bak
    Info ("previous {0} kept as {1}" -f $p.Name, $bak)
  }
  Copy-Item -LiteralPath $p.Staged -Destination $dest -Recurse
  Info ("installed " + $dest)
}
Step 'Done'
Info 'Start Basecamp with the same user directory and open the Blockchain app.'
exit 0
