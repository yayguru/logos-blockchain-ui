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

.PARAMETER UserDir        Basecamp user directory (the one holding modules\ and plugins\).
.PARAMETER ModuleLgx      Path to blockchain_module-...-windows-x86_64.lgx (optional if only the UI changes).
.PARAMETER UiLgx          Path to blockchain_ui-...-windows-x86_64.lgx (optional if only the module changes).
.PARAMETER ManifestFile   Path to a signed release manifest (logos-blockchain-update.json; its .sig file must
                          sit beside it). Verifies the RSA-3072 release signature, package size, SHA-256, and
                          package root hash.
.PARAMETER Sha256         Expected SHA-256 of each given .lgx, as Name=hex (repeatable), e.g.
                          -Sha256 blockchain_module=ab12...,blockchain_ui=cd34...
.PARAMETER AllowUnsigned  Allow installing local/developer .lgx files without -ManifestFile or -Sha256.
.PARAMETER DryRun         Check and unpack into a temp folder only; change nothing.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$UserDir,
  [string]$ModuleLgx = '',
  [string]$UiLgx = '',
  [string]$ManifestFile = '',
  [string[]]$Sha256 = @(),
  [switch]$AllowUnsigned,
  [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$AppId = 'LogosBlockchainBasecamp'
# Release key (RSA-3072, public part only). The private key never leaves the maintainer's build machine.
$PubMod = '91800146f96d9ec5cdb5312b1a71e6d59addf5bf53f877904dcf469e8a566a0d232ac97ed753dda56384a9d4cfde564cf421b70ef05ee5930a80f465c1fe2d591d898ae489dc0b032da21fc28da70ceb94d1bc68207a0e62ee75342a6492d9b8ebda23da9151e25e7e1bb53b921e47e144cb071390a553c1a23567cfb5748531524782ef88718225a36bf88fa05f4309f3114a5aaf8ea581b6e5b9bc4a8842a9755deb8315b6343f5199975932e22301202b756316b6bf47f1e37d94c8790eede7d624cb312d7cf95f0839b52462a8e359109f096645e51aaff3ebe5cb53a89d883a2746f106e9d98403f58e5aeec6f72db663c86736494e05b71d2409a740998a67190e6a0157ee8b3afc476a854811df7e6c71b4cbfe215a4420776daf2c1d44f72e23ebd546c8762f48a7788a336873922c5624c9f43e872893db96f27002da005cfe9db99363e196cad618f534efcb4e37dd658f7ddeb8b4462ceece943c9eb4d03a798d6c9afd6887c94fa9a5c275394f21eee666edcea240c7d5be18db'
$PubExp = '010001'

function Step([string]$s) { Write-Host ("==> " + $s) -ForegroundColor Cyan }
function Info([string]$s) { Write-Host ("    " + $s) }
function Fail([string]$s, [int]$code) { Write-Host ("ERROR: " + $s) -ForegroundColor Red; exit $code }
function Sha([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() }
function Hex2Bytes([string]$h) { $b = New-Object byte[] ($h.Length / 2); for ($i = 0; $i -lt $b.Length; $i++) { $b[$i] = [Convert]::ToByte($h.Substring($i * 2, 2), 16) }; $b }
function Verify-Sig([byte[]]$data, [byte[]]$sig) {
  $rsa = New-Object Security.Cryptography.RSACryptoServiceProvider
  $p = New-Object Security.Cryptography.RSAParameters
  $p.Modulus = Hex2Bytes $PubMod; $p.Exponent = Hex2Bytes $PubExp
  $rsa.ImportParameters($p)
  try { $rsa.VerifyData($data, [Security.Cryptography.SHA256]::Create(), $sig) } catch { $false }
}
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

$Kinds = @{ blockchain_module = 'modules'; blockchain_ui = 'plugins' }
$UserDir = [IO.Path]::GetFullPath($UserDir.TrimEnd('\', '/'))

$want = @{}
foreach ($s in ($Sha256 -join ',').Split(',')) {
  if (-not $s) { continue }
  $k, $v = $s.Split('=', 2)
  if (-not $v -or -not $Kinds.ContainsKey($k.Trim()) -or $v.Trim().ToLower() -notmatch '^[0-9a-f]{64}$') { Fail "bad -Sha256 entry '$s' (use blockchain_module=<64-hex> or blockchain_ui=<64-hex>)" 2 }
  $want[$k.Trim()] = $v.Trim().ToLower()
}

$todo = @()
if ($ModuleLgx) { $todo += @{ Name = 'blockchain_module'; File = [IO.Path]::GetFullPath($ModuleLgx) } }
if ($UiLgx)     { $todo += @{ Name = 'blockchain_ui';     File = [IO.Path]::GetFullPath($UiLgx) } }
if ($todo.Count -eq 0) { Fail 'Give -ModuleLgx and/or -UiLgx.' 2 }

$manifestPkgs = @{}
if ($ManifestFile) {
  $mfPath = [IO.Path]::GetFullPath($ManifestFile)
  $sfPath = if ($mfPath -match '\.json$') { $mfPath -replace '\.json$', '.sig' } else { $mfPath + '.sig' }
  if (-not (Test-Path -LiteralPath $mfPath)) { Fail ("manifest file not found: " + $mfPath) 3 }
  if (-not (Test-Path -LiteralPath $sfPath)) { Fail ("manifest signature not found: " + $sfPath) 3 }
  $mb = [IO.File]::ReadAllBytes($mfPath)
  try { $sb = [Convert]::FromBase64String(([IO.File]::ReadAllText($sfPath)).Trim()) } catch { Fail 'the manifest signature is damaged' 4 }
  if (-not (Verify-Sig $mb $sb)) { Fail 'SIGNATURE CHECK FAILED: the release manifest is not signed by the release key.' 4 }
  try { $relMan = ([Text.Encoding]::UTF8.GetString($mb)).TrimStart([char]0xFEFF) | ConvertFrom-Json } catch { Fail 'the manifest is not valid JSON' 4 }
  if ($relMan.app -ne $AppId -or -not $relMan.release -or -not $relMan.packages) { Fail 'the manifest has the wrong format' 4 }
  foreach ($mp in $relMan.packages) {
    $mpName = [string]$mp.name
    if (-not $Kinds.ContainsKey($mpName)) { Fail ("manifest lists an unknown package {0}" -f $mpName) 4 }
    if ($manifestPkgs.ContainsKey($mpName)) { Fail ("manifest lists duplicate package {0}" -f $mpName) 4 }
    $mpSha = [string]$mp.sha256
    $mpRoot = [string]$mp.root
    if ($mpSha -notmatch '^[0-9a-f]{64}$' -or $mpRoot -notmatch '^[0-9a-f]{64}$') { Fail 'manifest has a bad checksum field' 4 }
    if ($want.ContainsKey($mpName) -and $want[$mpName] -ne $mpSha) { Fail ("-Sha256 for {0} does not match -ManifestFile" -f $mpName) 2 }
    $want[$mpName] = $mpSha
    $manifestPkgs[$mpName] = $mp
  }
  Info ("Signed release manifest OK: {0}" -f $relMan.release)
}

$unverified = @($todo | Where-Object { -not $want.ContainsKey($_.Name) } | ForEach-Object { $_.Name })
if ($unverified.Count -gt 0 -and -not $AllowUnsigned) {
  Fail ("refusing to install unverified package(s) ({0}). Pass -ManifestFile <logos-blockchain-update.json> (with its matching .sig) or -Sha256 <name>=<sha256> for every package, or pass -AllowUnsigned for local developer builds." -f ($unverified -join ', ')) 2
}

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
  if ($manifestPkgs.ContainsKey($p.Name) -and (Get-Item -LiteralPath $p.File).Length -ne [int64]$manifestPkgs[$p.Name].size) {
    Fail ("{0}: wrong size (does not match signed manifest)" -f $p.Name) 3
  }
  $h = Sha $p.File
  if ($want.ContainsKey($p.Name)) {
    if ($want[$p.Name] -ne $h) { Fail ("{0}: sha256 mismatch (got {1})" -f $p.Name, $h) 3 }
  } else {
    Write-Host ("    WARNING: {0}: installing without signature or SHA-256 verification (-AllowUnsigned)" -f $p.Name) -ForegroundColor Yellow
  }
  Assert-SafeArchive $tar $p.File 6
  $x = Join-Path $work $p.Name
  New-Item -ItemType Directory -Force -Path $x | Out-Null
  & $tar -xzf $p.File -C $x
  if ($LASTEXITCODE -ne 0) { Fail ("could not unpack " + $p.File) 6 }
  Assert-NoReparsePoints $x 6
  $m = Get-Content -LiteralPath (Join-Path $x 'manifest.json') -Raw | ConvertFrom-Json
  if ($m.name -ne $p.Name) { Fail ("{0}: manifest names {1}, expected {2}" -f $p.File, $m.name, $p.Name) 6 }
  if ($manifestPkgs.ContainsKey($p.Name) -and [string]$m.hashes.root -ne [string]$manifestPkgs[$p.Name].root) {
    Fail ("{0}: package root hash does not match the signed manifest" -f $p.Name) 6
  }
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
