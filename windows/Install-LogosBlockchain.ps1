<#
.SYNOPSIS
  One-click setup of the Logos Blockchain node + UI (Unofficial Windows build) in Logos Basecamp.

.DESCRIPTION
  1. Installs the newest Logos Basecamp for Windows that this build was tested with (official
     logos-co setup, sha256-pinned; 0.4.2 at the time of writing) if Basecamp is missing or
     OLDER (an older Basecamp is upgraded in place; existing profiles and data are kept). A
     Basecamp that is the same or NEWER is never touched: this script never downgrades or
     reinstalls it.
     With -Latest it asks GitHub for the newest Windows setup of logos-co/logos-basecamp instead
     (used only when it is newer than the tested one and GitHub publishes its sha256).
  2. Downloads blockchain_module and blockchain_ui (.lgx, sha256-pinned) from the GitHub release.
  3. Unpacks them directly into Logos Basecamp's standard user profile
     (%APPDATA%\Logos\LogosBasecamp by default), using the same layout Basecamp's
     "Install Local Package" writes (a direct folder write, so it also works on Basecamp 0.4.2,
     whose Package Manager refuses these two package names because they are Logos catalogue
     names). Existing module_data, wallets, configs, and other modules are never touched, and
     nothing is added to Basecamp's trusted keyring.
  4. Starts official Logos Basecamp normally (no extra desktop folders or custom shortcuts).
  In the Blockchain app, "Quick start" writes the node config and starts the node (or keep
  your existing config/wallet if upgrading in place). From then on the module restarts the same
  node (and mining) by itself, also after updates of the UI ("Resume after restart", on by default).

  It never generates keys or configs itself, never touches module_data or wallets, and refuses
  to run while Basecamp is open on the target profile.

.PARAMETER UserDir   Optional custom Basecamp user directory (default: %APPDATA%\Logos\LogosBasecamp).
.PARAMETER ModuleLgx Use this local blockchain_module .lgx instead of downloading (its sha256 must match).
.PARAMETER UiLgx     Use this local blockchain_ui .lgx instead of downloading (its sha256 must match).
.PARAMETER Latest    Resolve the newest Basecamp Windows setup from the GitHub releases API instead of using
                     the tested pin (never lower than the pin; needs the sha256 GitHub lists for the file).
.PARAMETER DryRun    Check and unpack into a temp folder only; change nothing.
.PARAMETER AssumeInstalledVersion  Only with -DryRun: pretend this Basecamp version is installed (to see the decision).
.PARAMETER NoLaunch  Do not start Basecamp at the end.
#>
[CmdletBinding()]
param(
  [string]$UserDir = (Join-Path $env:APPDATA 'Logos\LogosBasecamp'),
  [string]$ModuleLgx = '',
  [string]$UiLgx = '',
  [switch]$Latest,
  [switch]$DryRun,
  [string]$AssumeInstalledVersion = '',
  [switch]$NoLaunch
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# ---- pinned artifacts (filled in per release) ----
$Release = '@RELEASE_TAG@'
$Packages = @(
  @{ Name = 'blockchain_module'; Kind = 'modules'; Url = '@MODULE_URL@'; Sha256 = '@MODULE_SHA@' },
  @{ Name = 'blockchain_ui';     Kind = 'plugins'; Url = '@UI_URL@';     Sha256 = '@UI_SHA@' }
)
$Basecamp = @{
  # Newest Windows Basecamp this build was tested with (packages load by direct install, update path works).
  Version = '0.4.2'
  Url    = 'https://github.com/logos-co/logos-basecamp/releases/download/0.4.2/logos-basecamp-0.4.2-x86_64-setup.exe'
  Sha256 = 'ddedbfd0d31f3c4f87d859f50aab303e234382a3f1f79c4f3deb1736eafe7208'
  Exe    = (Join-Path $env:LOCALAPPDATA 'Programs\Logos Basecamp\bin\LogosBasecamp.exe')
}
# The official setup installs to "%LOCALAPPDATA%\Programs\Logos Basecamp"; prefer the location it registered.
function Resolve-BasecampExe {
  $k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Logos Basecamp'
  $loc = (Get-ItemProperty -LiteralPath $k -ErrorAction SilentlyContinue).InstallLocation
  if ($loc) { $e = Join-Path $loc 'bin\LogosBasecamp.exe'; if (Test-Path -LiteralPath $e) { return $e } }
  return (Join-Path $env:LOCALAPPDATA 'Programs\Logos Basecamp\bin\LogosBasecamp.exe')
}
$Basecamp.Exe = Resolve-BasecampExe

function Step([string]$s) { Write-Host ("==> " + $s) -ForegroundColor Cyan }
function Info([string]$s) { Write-Host ("    " + $s) }
function Fail([string]$s, [int]$code) { Write-Host ("ERROR: " + $s) -ForegroundColor Red; exit $code }
function Sha([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() }
function Assert-SafeArchive([string]$tarExe, [string]$archive, [int]$failCode = 6) {
  $tv = @(& $tarExe -tvzf $archive)
  if ($LASTEXITCODE -ne 0) { Fail ("could not inspect archive " + $archive) $failCode }
  if ($tv.Count -eq 0) { Fail ("archive is empty: " + $archive) $failCode }
  foreach ($raw in $tv) {
    $line = [string]$raw -replace '\r$', ''
    if ($line -notmatch '^[-d][rwxstST-]{9}') {
      Fail ("archive contains disallowed entry type (symlink, hardlink, device, or FIFO) in {0}: {1}" -f $archive, $line) $failCode
    }
  }
  $tz = @(& $tarExe -tzf $archive)
  if ($LASTEXITCODE -ne 0) { Fail ("could not list archive members in " + $archive) $failCode }
  if ($tz.Count -ne $tv.Count) { Fail ("archive listing mismatch in " + $archive) $failCode }
  foreach ($raw in $tz) {
    $member = [string]$raw -replace '\r$', ''
    if ([string]::IsNullOrWhiteSpace($member)) { Fail ("archive contains empty member path in " + $archive) $failCode }
    if ($member -match '[\x00-\x1f]') { Fail ("archive contains control character in member path in {0}: {1}" -f $archive, $member) $failCode }
    if ($member -match '^[/\\]') { Fail ("archive contains absolute or UNC member path in {0}: {1}" -f $archive, $member) $failCode }
    if ($member -match '^[A-Za-z]:' -or $member -match ':') { Fail ("archive contains drive-prefixed or colon member path in {0}: {1}" -f $archive, $member) $failCode }
    $segs = $member -split '[/\\]'
    if ($segs -contains '..') { Fail ("archive contains path traversal segment '..' in {0}: {1}" -f $archive, $member) $failCode }
  }
}
function Assert-NoReparsePoints([string]$root, [int]$failCode = 6) {
  $rootItem = Get-Item -LiteralPath $root -Force
  if (($rootItem.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
    Fail ("unsafe reparse point in staging directory: {0}" -f $root) $failCode
  }
  $queue = New-Object 'System.Collections.Generic.Queue[string]'
  $queue.Enqueue($root)
  while ($queue.Count -gt 0) {
    $dir = $queue.Dequeue()
    foreach ($item in @(Get-ChildItem -LiteralPath $dir -Force)) {
      if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        Fail ("archive extracted a reparse point (symlink/junction): {0}" -f $item.FullName) $failCode
      }
      if ($item.PSIsContainer) {
        $queue.Enqueue($item.FullName)
      }
    }
  }
}

# ---- version helpers (semantic versions such as 0.4.1, 0.4.2-rc.1, 0.4.2) ----
function Parse-Ver([string]$s) {
  if ($s -notmatch '^\s*v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z][0-9A-Za-z.-]*))?') { return $null }
  return @{ Raw = $s.Trim(); Nums = @([int]$Matches[1], [int]$Matches[2], [int]$Matches[3]); Pre = [string]$Matches[4] }
}
# 1 if a is newer than b, -1 if older, 0 if equal. A release (no suffix) is newer than its own rc.
function Compare-Ver($a, $b) {
  for ($i = 0; $i -lt 3; $i++) { if ($a.Nums[$i] -gt $b.Nums[$i]) { return 1 } ; if ($a.Nums[$i] -lt $b.Nums[$i]) { return -1 } }
  if (-not $a.Pre -and -not $b.Pre) { return 0 }
  if (-not $a.Pre) { return 1 }
  if (-not $b.Pre) { return -1 }
  $x = $a.Pre.Split('.'); $y = $b.Pre.Split('.')
  for ($i = 0; $i -lt [Math]::Max($x.Count, $y.Count); $i++) {
    if ($i -ge $x.Count) { return -1 }
    if ($i -ge $y.Count) { return 1 }
    $xn = $x[$i] -match '^\d+$'; $yn = $y[$i] -match '^\d+$'
    if ($xn -and $yn) { $d = [int64]$x[$i] - [int64]$y[$i]; if ($d -ne 0) { return [Math]::Sign($d) } }
    elseif ($xn) { return -1 }
    elseif ($yn) { return 1 }
    else { $d = [string]::CompareOrdinal($x[$i], $y[$i]); if ($d -ne 0) { return [Math]::Sign($d) } }
  }
  return 0
}
# Newest Basecamp Windows setup on GitHub whose sha256 GitHub publishes; $null when it cannot be told.
function Resolve-LatestBasecamp {
  try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $rel = Invoke-RestMethod -UseBasicParsing -Uri 'https://api.github.com/repos/logos-co/logos-basecamp/releases?per_page=50' -Headers @{ 'User-Agent' = 'logos-blockchain-setup'; 'Accept' = 'application/vnd.github+json' }
  } catch { Info ("could not ask GitHub for the newest Basecamp: " + $_.Exception.Message); return $null }
  $best = $null
  foreach ($r in $rel) {
    if ($r.draft) { continue }
    foreach ($a in $r.assets) {
      if ($a.name -notmatch '^logos-basecamp-(.+)-x86_64-setup\.exe$') { continue }
      $v = Parse-Ver $Matches[1]
      if (-not $v) { continue }
      if ([string]$a.browser_download_url -notmatch '^https://github\.com/logos-co/logos-basecamp/releases/download/[A-Za-z0-9._%-]+/[A-Za-z0-9._%-]+$') { continue }
      if ([string]$a.digest -notmatch '^sha256:([0-9a-f]{64})$') { continue }
      if (-not $best -or (Compare-Ver $v $best.V) -gt 0) { $best = @{ V = $v; Version = $v.Raw; Url = [string]$a.browser_download_url; Sha256 = $Matches[1] } }
    }
  }
  return $best
}

function Fetch([string]$url, [string]$sha, [string]$dest) {
  if (Test-Path -LiteralPath $dest) { if ((Sha $dest) -eq $sha) { return } ; Remove-Item -LiteralPath $dest -Force }
  Info ("download " + $url)
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing
  $h = Sha $dest
  if ($h -ne $sha) { Remove-Item -LiteralPath $dest -Force; Fail ("sha256 mismatch for {0}: got {1}, expected {2}" -f $url, $h, $sha) 3 }
}

if (-not [Environment]::Is64BitOperatingSystem) { Fail 'Windows x64 is required.' 2 }
if ($Release -like '@*') { Fail 'This copy of the script has no pinned release. Use the one attached to a GitHub release.' 2 }
$DefaultUserDir = [IO.Path]::GetFullPath((Join-Path $env:APPDATA 'Logos\LogosBasecamp')).TrimEnd('\')
$UserDir = [IO.Path]::GetFullPath($UserDir).TrimEnd('\')
$IsDefaultUserDir = ($UserDir.ToLower() -eq $DefaultUserDir.ToLower())
$work = Join-Path $env:TEMP ('logos-blockchain-setup-' + $Release)
New-Item -ItemType Directory -Force -Path $work | Out-Null

Step "Logos Blockchain setup ($Release)$(if ($DryRun) { ' - dry run' })"
Info ("Basecamp profile: " + $UserDir + $(if ($IsDefaultUserDir) { ' (standard default)' } else { ' (custom -UserDir)' }))

# ---- 1. Basecamp ----
Step 'Logos Basecamp'
function BasecampVersion {
  $k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Logos Basecamp'
  $v = (Get-ItemProperty -LiteralPath $k -ErrorAction SilentlyContinue).DisplayVersion
  if ($v) { return [string]$v } ; return ''
}
$have = BasecampVersion
if ($AssumeInstalledVersion) { if ($DryRun) { $have = $AssumeInstalledVersion } else { Fail '-AssumeInstalledVersion works only with -DryRun.' 2 } }
$target = @{ Version = $Basecamp.Version; Url = $Basecamp.Url; Sha256 = $Basecamp.Sha256 }
$target.V = Parse-Ver $target.Version
if ($Latest) {
  $l = Resolve-LatestBasecamp
  if ($l -and (Compare-Ver $l.V $target.V) -gt 0) {
    Info ("newest Basecamp on GitHub: {0} (newer than the tested {1}; this build has not been tested with it)" -f $l.Version, $target.Version)
    $target = $l
  } elseif ($l) { Info ("newest Basecamp on GitHub is {0}; using {1}" -f $l.Version, $target.Version) }
  else { Info ("using the tested Basecamp {0}" -f $target.Version) }
}
$haveV = Parse-Ver $have
$exeThere = Test-Path -LiteralPath $Basecamp.Exe
# Install only when Basecamp is missing or OLDER than the target. Same or newer is left alone, always.
$needSetup = $false
if (-not $exeThere) { $needSetup = $true }
elseif (-not $haveV) { Info ("found {0}; its version ('{1}') cannot be read, so it is left as it is" -f $Basecamp.Exe, $have) }
elseif ((Compare-Ver $haveV $target.V) -lt 0) { $needSetup = $true }
if (-not $needSetup) {
  if ($exeThere -and $haveV) {
    if ((Compare-Ver $haveV $target.V) -eq 0) { Info ("found {0} {1}: already the target version, left as it is" -f $Basecamp.Exe, $have) }
    else { Info ("found {0} {1}: newer than {2}, left as it is (never downgraded)" -f $Basecamp.Exe, $have, $target.Version) }
  }
} elseif ($DryRun) {
  Info ("installed: '{0}'; a real run would install the official Basecamp {1} setup" -f $have, $target.Version)
} else {
  $anyBc = @(Get-Process -Name LogosBasecamp -ErrorAction SilentlyContinue)
  if ($anyBc.Count -gt 0) { Fail ("Basecamp {0} must be upgraded to {1}. Quit Basecamp (right-click its icon next to the clock -> Quit) and run the setup again." -f $(if ($have) { $have } else { '(unknown)' }), $target.Version) 5 }
  $setup = Join-Path $work 'logos-basecamp-setup.exe'
  Fetch $target.Url $target.Sha256 $setup
  Info ("running the official Basecamp {0} setup (silent)" -f $target.Version)
  $p = Start-Process -FilePath $setup -ArgumentList '/S' -Wait -PassThru
  $Basecamp.Exe = Resolve-BasecampExe
  if ($p.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $Basecamp.Exe)) { Fail ("Basecamp setup failed (exit {0}). Install it by hand from {1} and run this again." -f $p.ExitCode, $target.Url) 4 }
}

# ---- 2. refuse while Basecamp runs on this profile ----
$running = @(Get-CimInstance Win32_Process -Filter "Name='LogosBasecamp.exe'" -ErrorAction SilentlyContinue | Where-Object {
  $cmd = if ($_.CommandLine) { ($_.CommandLine -replace '/', '\').ToLower() } else { '' }
  if ($cmd.Contains($UserDir.ToLower())) { return $true }
  if ($IsDefaultUserDir -and ($cmd -notmatch '--user-dir')) { return $true }
  return $false
})
if ($running.Count -gt 0 -and -not $DryRun) { Fail 'Logos Basecamp is running with this profile. Quit it (right-click the Basecamp icon next to the clock -> Quit) and run the setup again.' 5 }

# ---- 3. packages ----
Step 'Packages'
$stage = Join-Path $work 'stage'
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
if (-not (Test-Path -LiteralPath $tar)) { Fail 'tar.exe is missing (Windows 10 1803 or newer is required).' 2 }
foreach ($pkg in $Packages) {
  $file = Join-Path $work ($pkg.Name + '.lgx')
  $local = if ($pkg.Name -eq 'blockchain_module') { $ModuleLgx } else { $UiLgx }
  if ($local) {
    if ((Sha $local) -ne $pkg.Sha256) { Fail ("{0} does not match the pinned sha256 {1}" -f $local, $pkg.Sha256) 3 }
    Copy-Item -LiteralPath $local -Destination $file -Force
  } else {
    Fetch $pkg.Url $pkg.Sha256 $file
  }
  Assert-SafeArchive $tar $file 6
  $x = Join-Path $stage $pkg.Name
  New-Item -ItemType Directory -Force -Path $x | Out-Null
  & $tar -xzf $file -C $x
  if ($LASTEXITCODE -ne 0) { Fail ("could not unpack " + $file) 6 }
  Assert-NoReparsePoints $x 6
  $m = Get-Content -LiteralPath (Join-Path $x 'manifest.json') -Raw | ConvertFrom-Json
  if ($m.name -ne $pkg.Name) { Fail ("{0}: manifest names {1}" -f $file, $m.name) 6 }
  $variant = Join-Path $x 'variants\windows-x86_64'
  if (-not (Test-Path -LiteralPath $variant)) { Fail ("{0} has no windows-x86_64 variant" -f $file) 6 }
  # The installed layout: variant files at the top, plus manifest, signature, assets.
  $out = Join-Path $stage ($pkg.Name + '.installed')
  New-Item -ItemType Directory -Force -Path $out | Out-Null
  Copy-Item -Path (Join-Path $variant '*') -Destination $out -Recurse -Force
  Copy-Item -LiteralPath (Join-Path $x 'manifest.json'), (Join-Path $x 'manifest.sig') -Destination $out -Force
  if (Test-Path -LiteralPath (Join-Path $x 'assets')) { Copy-Item -LiteralPath (Join-Path $x 'assets') -Destination $out -Recurse -Force }
  Set-Content -LiteralPath (Join-Path $out 'variant') -Value 'windows-x86_64' -NoNewline -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $out '.lgpm-source') -Value ('file:///' + ($file -replace '\\', '/')) -NoNewline -Encoding ASCII
  $pkg.Staged = $out
  Info ("{0} {1} ({2}) verified and unpacked" -f $m.name, $m.version, $pkg.Sha256.Substring(0, 12))
}

if ($DryRun) {
  Step 'Dry run: nothing was changed'
  foreach ($pkg in $Packages) { Info ("would install {0} -> {1}" -f $pkg.Staged, (Join-Path (Join-Path $UserDir $pkg.Kind) $pkg.Name)) }
  exit 0
}

# ---- 4. install ----
Step 'Install'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
foreach ($pkg in $Packages) {
  $dest = Join-Path (Join-Path $UserDir $pkg.Kind) $pkg.Name
  New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
  if (Test-Path -LiteralPath $dest) {
    # Outside modules\ and plugins\: Basecamp would load a copy left in there.
    $bak = Join-Path $UserDir ("backups\{0}-{1}" -f $pkg.Name, $stamp)
    New-Item -ItemType Directory -Force -Path (Split-Path $bak) | Out-Null
    Move-Item -LiteralPath $dest -Destination $bak
    Info ("previous {0} kept as {1}" -f $pkg.Name, $bak)
  }
  Copy-Item -LiteralPath $pkg.Staged -Destination $dest -Recurse
  Info ("installed " + $dest)
}

# ---- 5. launch ----
Step 'Done'
Info 'Existing wallets, node configs, and module_data were left untouched.'
Info 'Open the Blockchain app in Basecamp to use your existing node or press Quick start for a new one.'
if (-not $NoLaunch) {
  if ($IsDefaultUserDir) { Start-Process -FilePath $Basecamp.Exe }
  else { Start-Process -FilePath $Basecamp.Exe -ArgumentList ('--user-dir "{0}"' -f $UserDir) }
}
exit 0
