<#
.SYNOPSIS
  One-click update of the Logos Blockchain node + UI (unofficial Windows build) in Logos Basecamp.
  Maintainer: OPDE. Started by the "Update now" button in the Blockchain app (Settings > About).

.DESCRIPTION
  1. Downloads the release manifest (logos-blockchain-update.json + .sig) of the latest GitHub
     release of the Windows build and checks its RSA-3072 / SHA-256 signature against the release
     key built into this script (the same key that signs the standalone node's updates).
     A manifest that is not signed by that key is refused before anything is downloaded.
  2. Compares the packages it lists with the installed ones (the package root hash in manifest.json).
  3. Downloads the .lgx files, checks size + SHA-256 from the signed manifest and the root hash
     inside each package, and unpacks them into the layout Basecamp itself installs.
  4. Asks this Basecamp to close and waits until it and the node have exited (it never kills them).
     Nothing is changed while Basecamp runs.
  5. Swaps the packages in (the previous ones are kept under <user dir>\backups) and starts
     Basecamp again with the same arguments. The module's "Resume after restart" then starts the
     same single node again and re-arms mining if it was on.
  Keys, wallets, node config and chain data are never read or touched.

.PARAMETER UserDir      Basecamp user directory (the one holding modules\ and plugins\).
.PARAMETER BasecampPid  Process id of the Basecamp that runs from UserDir (optional; found by command line otherwise).
.PARAMETER CheckOnly    Print the verdict as one JSON line and exit (0 = up to date, 10 = update available, other = error).
.PARAMETER ManifestUrl  Override the manifest location (must be https://github.com/yayguru/...).
.PARAMETER ManifestFile Test only: read a local manifest (+ .sig beside it) instead; it must still carry the release signature.
.PARAMETER InstalledBuild  Build string of the running UI (e.g. 0.4.0-windows.7), passed by the app. When it is the same as or newer than the release in the manifest, nothing is offered: an older release is never installed over a newer build.
.PARAMETER Yes          Do not wait for Enter before closing Basecamp.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$UserDir,
  [int]$BasecampPid = 0,
  [switch]$CheckOnly,
  [string]$ManifestUrl = 'https://github.com/yayguru/logos-blockchain-ui/releases/latest/download/logos-blockchain-update.json',
  [string]$ManifestFile = '',
  [string]$InstalledBuild = '',
  [switch]$Yes
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$UpdaterVersion = 2
$AppId = 'LogosBlockchainBasecamp'
# Release key (RSA-3072, public part only). The private key never leaves the maintainer's build machine.
$PubMod = '91800146f96d9ec5cdb5312b1a71e6d59addf5bf53f877904dcf469e8a566a0d232ac97ed753dda56384a9d4cfde564cf421b70ef05ee5930a80f465c1fe2d591d898ae489dc0b032da21fc28da70ceb94d1bc68207a0e62ee75342a6492d9b8ebda23da9151e25e7e1bb53b921e47e144cb071390a553c1a23567cfb5748531524782ef88718225a36bf88fa05f4309f3114a5aaf8ea581b6e5b9bc4a8842a9755deb8315b6343f5199975932e22301202b756316b6bf47f1e37d94c8790eede7d624cb312d7cf95f0839b52462a8e359109f096645e51aaff3ebe5cb53a89d883a2746f106e9d98403f58e5aeec6f72db663c86736494e05b71d2409a740998a67190e6a0157ee8b3afc476a854811df7e6c71b4cbfe215a4420776daf2c1d44f72e23ebd546c8762f48a7788a336873922c5624c9f43e872893db96f27002da005cfe9db99363e196cad618f534efcb4e37dd658f7ddeb8b4462ceece943c9eb4d03a798d6c9afd6887c94fa9a5c275394f21eee666edcea240c7d5be18db'
$PubExp = '010001'
$AllowedUrl = '^https://github\.com/yayguru/(logos-blockchain-ui|logos-blockchain-module)/releases/(latest/)?download/[A-Za-z0-9._/-]+$'
$Kinds = @{ blockchain_module = 'modules'; blockchain_ui = 'plugins' }

$UserDir = [IO.Path]::GetFullPath($UserDir.TrimEnd('\','/'))
$StateDir = Join-Path $UserDir 'BlockchainUI'
$LogFile = Join-Path $StateDir 'update.log'
function Log([string]$s) {
  try { New-Item -ItemType Directory -Force -Path $StateDir | Out-Null; Add-Content -LiteralPath $LogFile -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz') + '  ' + $s) -Encoding UTF8 } catch {}
}
function Say([string]$s, [string]$color = 'Gray') { if (-not $CheckOnly) { Write-Host $s -ForegroundColor $color }; Log $s }
function Result($obj, [int]$code) {
  if ($CheckOnly) { Write-Output ($obj | ConvertTo-Json -Compress -Depth 5) }
  exit $code
}
function Fail([string]$msg, [int]$code = 2) {
  Log ('ERROR ' + $msg)
  if ($CheckOnly) { Result @{ status = 'error'; error = $msg; updater = $UpdaterVersion } $code }
  Write-Host ''
  Write-Host ('Update stopped: ' + $msg) -ForegroundColor Red
  Write-Host 'Nothing was changed unless a step above says so. Press Enter to close.'
  [void](Read-Host)
  exit $code
}
function Hex2Bytes([string]$h) { $b = New-Object byte[] ($h.Length / 2); for ($i = 0; $i -lt $b.Length; $i++) { $b[$i] = [Convert]::ToByte($h.Substring($i * 2, 2), 16) }; $b }
function Verify-Sig([byte[]]$data, [byte[]]$sig) {
  $rsa = New-Object Security.Cryptography.RSACryptoServiceProvider
  $p = New-Object Security.Cryptography.RSAParameters
  $p.Modulus = Hex2Bytes $PubMod; $p.Exponent = Hex2Bytes $PubExp
  $rsa.ImportParameters($p)
  try { $rsa.VerifyData($data, [Security.Cryptography.SHA256]::Create(), $sig) } catch { $false }
}
function Sha([string]$path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLower() }
function Assert-SafeArchive([string]$tarExe, [string]$archive, [int]$failCode = 5) {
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
function Assert-NoReparsePoints([string]$root, [int]$failCode = 5) {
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
function Fetch([string]$url, [string]$dest) {
  if ($url -notmatch $AllowedUrl) { throw "refused download location $url" }
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  $wc = New-Object Net.WebClient
  $wc.Headers.Add('User-Agent', 'LogosBlockchain-updater/' + $UpdaterVersion)
  try { $wc.DownloadFile($url, $dest) } finally { $wc.Dispose() }
}
# Compares "0.4.0-windows.N" builds with a release tag "v0.4.0-windows.N".
# 'newer' / 'equal' / 'older': the installed build against the release; 'unknown' when either does not parse.
function Compare-UiBuild([string]$installed, [string]$release) {
  $re = '^v?(\d+)\.(\d+)\.(\d+)[-+]windows\.(\d+)$'
  $a = [regex]::Match(([string]$installed).Trim(), $re); $b = [regex]::Match(([string]$release).Trim(), $re)
  if (-not $a.Success -or -not $b.Success) { return 'unknown' }
  for ($i = 1; $i -le 4; $i++) {
    $x = [int64]$a.Groups[$i].Value; $y = [int64]$b.Groups[$i].Value
    if ($x -gt $y) { return 'newer' }
    if ($x -lt $y) { return 'older' }
  }
  return 'equal'
}
function Installed-Root([string]$name) {
  $m = Join-Path (Join-Path (Join-Path $UserDir $Kinds[$name]) $name) 'manifest.json'
  if (-not (Test-Path -LiteralPath $m)) { return '' }
  try { return [string]((Get-Content -LiteralPath $m -Raw | ConvertFrom-Json).hashes.root) } catch { return '' }
}

if (-not (Test-Path -LiteralPath (Join-Path $UserDir 'plugins\blockchain_ui'))) { Fail "$UserDir has no plugins\blockchain_ui; this is not the Basecamp user directory of the Blockchain app." }
$work = Join-Path $env:TEMP 'logos-blockchain-update'
New-Item -ItemType Directory -Force -Path $work | Out-Null

# ---- 1. signed manifest ----
if (-not $CheckOnly) { Write-Host 'Logos Blockchain update (unofficial Windows build, maintainer OPDE)' -ForegroundColor Cyan }
Log "start updater v$UpdaterVersion user dir $UserDir checkOnly=$CheckOnly"
$mf = Join-Path $work 'manifest.json'; $sf = Join-Path $work 'manifest.sig'
if ($ManifestFile) {
  try { Copy-Item -LiteralPath $ManifestFile -Destination $mf -Force; Copy-Item -LiteralPath ($ManifestFile -replace '\.json$', '.sig') -Destination $sf -Force } catch { Fail ('could not read the manifest file: ' + $_.Exception.Message) 3 }
} else {
  try { Fetch $ManifestUrl $mf; Fetch ($ManifestUrl -replace '\.json$', '.sig') $sf } catch { Fail ('could not download the release manifest: ' + $_.Exception.Message) 3 }
}
$mb = [IO.File]::ReadAllBytes($mf)
try { $sb = [Convert]::FromBase64String(([IO.File]::ReadAllText($sf)).Trim()) } catch { Fail 'the manifest signature is damaged' 4 }
if (-not (Verify-Sig $mb $sb)) { Fail 'SIGNATURE CHECK FAILED: the release manifest is not signed by the release key. Update refused.' 4 }
try { $m = ([Text.Encoding]::UTF8.GetString($mb)).TrimStart([char]0xFEFF) | ConvertFrom-Json } catch { Fail 'the manifest is not valid JSON' 4 }
if ($m.app -ne $AppId -or -not $m.release -or -not $m.packages) { Fail 'the manifest has the wrong format' 4 }
if ([int]$m.min_updater -gt $UpdaterVersion) { Fail ("release {0} needs a newer updater; install it once by hand from https://github.com/yayguru/logos-blockchain-ui/releases" -f $m.release) 4 }
Say ("Signed release manifest OK: {0}" -f $m.release) 'Green'

# ---- 2. compare ----
# Never offer a release that is not newer than the running UI build (the package roots differ
# between any two builds, so "differs from the manifest" alone would offer a downgrade).
if ($InstalledBuild) {
  $cmp = Compare-UiBuild $InstalledBuild ([string]$m.release)
  if ($cmp -eq 'newer' -or $cmp -eq 'equal') {
    $info = @{ release = [string]$m.release; notes = [string]$m.notes; packages = @(); updater = $UpdaterVersion; status = 'current'; installed = $InstalledBuild }
    Say ("Installed build {0} is {1} than the latest release {2}: nothing to update." -f $InstalledBuild, $(if ($cmp -eq 'equal') { 'the same as' } else { 'newer' }), $m.release) 'Green'
    if ($CheckOnly) { Result $info 0 }
    if ($Yes) { Start-Sleep -Seconds 5; exit 0 }
    Write-Host 'Press Enter to close.'; [void](Read-Host); exit 0
  }
}
$todo = @()
foreach ($p in $m.packages) {
  if (-not $Kinds.ContainsKey([string]$p.name)) { Fail ("manifest lists an unknown package {0}" -f $p.name) 4 }
  if ([string]$p.sha256 -notmatch '^[0-9a-f]{64}$' -or [string]$p.root -notmatch '^[0-9a-f]{64}$') { Fail 'manifest has a bad checksum field' 4 }
  if ([string]$p.url -notmatch $AllowedUrl) { Fail ("manifest points outside the release repositories: {0}" -f $p.url) 4 }
  $have = Installed-Root $p.name
  if ($have -ne [string]$p.root) { $todo += $p }
}
$info = @{ release = [string]$m.release; notes = [string]$m.notes; packages = @($todo | ForEach-Object { [string]$_.name + ' ' + [string]$_.version }); updater = $UpdaterVersion }
if ($todo.Count -eq 0) {
  $info.status = 'current'
  Say ("Already up to date ({0})." -f $m.release) 'Green'
  if ($CheckOnly) { Result $info 0 }
  if ($Yes) { Start-Sleep -Seconds 5; exit 0 }
  Write-Host 'Press Enter to close.'; [void](Read-Host); exit 0
}
if ($CheckOnly) { $info.status = 'available'; Result $info 10 }
Say ("Update available: {0} ({1})" -f $m.release, (($todo | ForEach-Object { $_.name }) -join ', ')) 'Yellow'
if ($m.notes) { Say ('  ' + $m.notes) }

# ---- 3. download + verify + unpack ----
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
if (-not (Test-Path -LiteralPath $tar)) { Fail 'tar.exe is missing (Windows 10 1803 or newer is required).' }
$stage = Join-Path $work ('stage-' + ($m.release -replace '[^A-Za-z0-9._-]', '_'))
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
foreach ($p in $todo) {
  $file = Join-Path $stage ($p.name + '.lgx')
  Say ("Downloading {0} {1} ..." -f $p.name, $p.version)
  try { Fetch $p.url $file } catch { Fail ("download failed for {0}: {1}" -f $p.name, $_.Exception.Message) 3 }
  if ((Get-Item -LiteralPath $file).Length -ne [int64]$p.size) { Fail ("{0}: wrong size" -f $p.name) 5 }
  $h = Sha $file
  if ($h -ne [string]$p.sha256) { Fail ("{0}: SHA-256 mismatch (got {1})" -f $p.name, $h) 5 }
  Assert-SafeArchive $tar $file 5
  $x = Join-Path $stage $p.name
  New-Item -ItemType Directory -Force -Path $x | Out-Null
  & $tar -xzf $file -C $x
  if ($LASTEXITCODE -ne 0) { Fail ("could not unpack {0}" -f $p.name) 5 }
  Assert-NoReparsePoints $x 5
  $pm = Get-Content -LiteralPath (Join-Path $x 'manifest.json') -Raw | ConvertFrom-Json
  if ($pm.name -ne $p.name) { Fail ("{0}: the package names {1}" -f $p.name, $pm.name) 5 }
  if ([string]$pm.hashes.root -ne [string]$p.root) { Fail ("{0}: package root hash does not match the signed manifest" -f $p.name) 5 }
  $variant = Join-Path $x 'variants\windows-x86_64'
  if (-not (Test-Path -LiteralPath $variant)) { Fail ("{0} has no windows-x86_64 variant" -f $p.name) 5 }
  # Installed layout, as Basecamp's own install writes it: variant files at the top + manifest, signature, assets.
  $out = Join-Path $stage ($p.name + '.installed')
  New-Item -ItemType Directory -Force -Path $out | Out-Null
  Copy-Item -Path (Join-Path $variant '*') -Destination $out -Recurse -Force
  Copy-Item -LiteralPath (Join-Path $x 'manifest.json'), (Join-Path $x 'manifest.sig') -Destination $out -Force
  if (Test-Path -LiteralPath (Join-Path $x 'assets')) { Copy-Item -LiteralPath (Join-Path $x 'assets') -Destination $out -Recurse -Force }
  Set-Content -LiteralPath (Join-Path $out 'variant') -Value 'windows-x86_64' -NoNewline -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $out '.lgpm-source') -Value ('file:///' + ($file -replace '\\', '/')) -NoNewline -Encoding ASCII
  $p | Add-Member -NotePropertyName Staged -NotePropertyValue $out -Force
  Say ("  {0} {1} verified (sha256 {2}..., root {3}...)" -f $p.name, $p.version, $h.Substring(0, 12), ([string]$p.root).Substring(0, 12)) 'Green'
}

# ---- 4. close this Basecamp (never kill) ----
function Find-Basecamp {
  $all = @(Get-CimInstance Win32_Process -Filter "Name='LogosBasecamp.exe'" -ErrorAction SilentlyContinue)
  if ($all.Count -eq 0) { return @() }
  if ($BasecampPid -gt 0) {
    # The caller may be a UI host process: walk up to the Basecamp that started it.
    $procs = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)
    $cur = $BasecampPid
    for ($i = 0; $i -lt 8 -and $cur -gt 0; $i++) {
      $hit = @($all | Where-Object { $_.ProcessId -eq $cur })
      if ($hit.Count -gt 0) { return $hit }
      $q = @($procs | Where-Object { $_.ProcessId -eq $cur })
      if ($q.Count -eq 0) { break }
      $cur = [int]$q[0].ParentProcessId
    }
  }
  $ud = $UserDir.ToLower()
  $mine = @($all | Where-Object { $_.CommandLine -and (($_.CommandLine -replace '/', '\').ToLower().Contains($ud)) })
  if ($mine.Count -gt 0) { return $mine }
  # Started without --user-dir: that Basecamp uses its default user directory, which may be this one.
  return @($all | Where-Object { -not $_.CommandLine -or -not $_.CommandLine.Contains('--user-dir') })
}
function Children([int[]]$roots) {
  $procs = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)
  $set = New-Object 'System.Collections.Generic.HashSet[int]'
  foreach ($r in $roots) { [void]$set.Add($r) }
  do {
    $added = $false
    foreach ($q in $procs) { if ($set.Contains([int]$q.ParentProcessId) -and -not $set.Contains([int]$q.ProcessId)) { [void]$set.Add([int]$q.ProcessId); $added = $true } }
  } while ($added)
  # Never wait for this updater itself (it may have been started from inside Basecamp).
  [void]$set.Remove([int]$PID)
  return @($set)
}
# Basecamp hides to the tray when its window is closed (closeEvent) and has no File menu on Windows:
# the tray menu's Quit is the only graceful exit. Open that menu through Qt's tray callback window
# (message WM_APP+101, NOTIFYICON_VERSION_4: lParam = WM_CONTEXTMENU) and invoke Quit - the same as
# right-click on the tray icon -> Quit. Nothing is killed.
function Quit-BasecampViaTray([int]$bcPid) {
  try {
    if (-not ('LbTrayQuit' -as [type])) {
      Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
      Add-Type -TypeDefinition @"
using System; using System.Text; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class LbTrayQuit {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  public static List<IntPtr> TrayWindows(uint pid) {
    var r = new List<IntPtr>();
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid) { var sb = new StringBuilder(256); GetClassName(h, sb, 256); if (sb.ToString().Contains("TrayIconMessageWindow")) r.Add(h); }
      return true; }, IntPtr.Zero);
    return r;
  }
}
"@
    }
    $A = [Windows.Automation.AutomationElement]
    $cond = New-Object Windows.Automation.AndCondition(
      (New-Object Windows.Automation.PropertyCondition($A::ControlTypeProperty, [Windows.Automation.ControlType]::MenuItem)),
      (New-Object Windows.Automation.PropertyCondition($A::NameProperty, 'Quit')))
    foreach ($h in [LbTrayQuit]::TrayWindows([uint32]$bcPid)) {
      [void][LbTrayQuit]::PostMessage($h, 0x8065, [IntPtr]((400 -shl 16) -bor 400), [IntPtr]0x007B)
      $until = (Get-Date).AddSeconds(8)
      while ((Get-Date) -lt $until) {
        Start-Sleep -Milliseconds 300
        $q = $A::RootElement.FindFirst([Windows.Automation.TreeScope]::Descendants, $cond)
        if ($q -and $q.Current.ProcessId -eq $bcPid) {
          $q.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
          Log ("Basecamp {0}: tray menu Quit" -f $bcPid)
          return $true
        }
      }
    }
  } catch { Log ("tray quit failed: " + $_.Exception.Message) }
  return $false
}
$bc = @(Find-Basecamp)
$exe = ''; $args0 = ''
if ($bc.Count -gt 0) {
  $exe = $bc[0].ExecutablePath
  $cl = [string]$bc[0].CommandLine
  # The arguments after the executable, kept for the restart.
  if ($cl.StartsWith('"')) { $args0 = $cl.Substring($cl.IndexOf('"', 1) + 1).Trim() } else { $i = $cl.IndexOf(' '); if ($i -gt 0) { $args0 = $cl.Substring($i + 1).Trim() } }
  $tree = Children @($bc | ForEach-Object { [int]$_.ProcessId })
  Say ''
  Say 'Basecamp has to close for the update. The node stops cleanly with it and starts again afterwards.' 'Yellow'
  if (-not $Yes) { Write-Host 'Press Enter to close Basecamp and install the update (or close this window to cancel).'; [void](Read-Host) }
  foreach ($b in $bc) { try { [void](Get-Process -Id $b.ProcessId -ErrorAction Stop).CloseMainWindow() } catch {} }
  foreach ($b in $bc) { [void](Quit-BasecampViaTray ([int]$b.ProcessId)) }
  Log ("asked Basecamp {0} to close; waiting for {1} processes" -f (($bc | ForEach-Object { $_.ProcessId }) -join ','), $tree.Count)
  $deadline = (Get-Date).AddMinutes(10); $hinted = $false; $t0 = Get-Date
  while ($true) {
    $left = @($tree | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue })
    if ($left.Count -eq 0) { break }
    if ((Get-Date) -gt $deadline) { Fail 'Basecamp did not close within 10 minutes. Nothing was installed. Quit it (right-click the Logos Basecamp icon next to the clock and choose Quit) and press the update button again.' 6 }
    if (-not $hinted -and ((Get-Date) - $t0).TotalSeconds -gt 60) { Say 'Still waiting... if Basecamp is still running, quit it yourself (right-click the Logos Basecamp icon next to the clock and choose Quit).' 'Yellow'; $hinted = $true }
    Start-Sleep -Seconds 2
  }
  Say 'Basecamp and the node have exited.' 'Green'
} else {
  Say 'Basecamp is not running from this user directory; installing directly.'
}
if (@(Find-Basecamp).Count -gt 0) { Fail 'Basecamp is running again; nothing was installed.' 6 }

# ---- 5. swap in ----
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$backupRoot = Join-Path $UserDir 'backups'
$done = @()
try {
  foreach ($p in $todo) {
    $dest = Join-Path (Join-Path $UserDir $Kinds[[string]$p.name]) $p.name
    New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
    $bak = ''
    if (Test-Path -LiteralPath $dest) {
      # Outside modules\ and plugins\: Basecamp would load a copy left in there.
      $bak = Join-Path $backupRoot ("{0}-{1}" -f $p.name, $stamp)
      New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
      Move-Item -LiteralPath $dest -Destination $bak
    }
    $done += @{ dest = $dest; bak = $bak }
    Copy-Item -LiteralPath $p.Staged -Destination $dest -Recurse
    Say ("Installed {0} {1}" -f $p.name, $p.version) 'Green'
  }
} catch {
  $err = $_.Exception.Message
  foreach ($d in $done) {
    try { if (Test-Path -LiteralPath $d.dest) { Remove-Item -LiteralPath $d.dest -Recurse -Force }; if ($d.bak) { Move-Item -LiteralPath $d.bak -Destination $d.dest } } catch {}
  }
  Fail ("install failed and was rolled back: " + $err) 7
}
# Keep the two newest backups of each package.
foreach ($n in $Kinds.Keys) {
  Get-ChildItem -LiteralPath $backupRoot -Directory -Filter ($n + '-*') -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -Skip 2 |
    ForEach-Object { try { Remove-Item -LiteralPath $_.FullName -Recurse -Force } catch {} }
}
Log ("installed release {0}" -f $m.release)

# ---- 6. start Basecamp again ----
if (-not $exe) {
  foreach ($c in @((Join-Path $env:LOCALAPPDATA 'Programs\LogosBasecamp\bin\LogosBasecamp.exe'), (Join-Path $env:LOCALAPPDATA 'Programs\Logos Basecamp\bin\LogosBasecamp.exe'))) { if (Test-Path -LiteralPath $c) { $exe = $c; break } }
}
if ($exe -and (Test-Path -LiteralPath $exe)) {
  if ($args0) { Start-Process -FilePath $exe -ArgumentList $args0 -WorkingDirectory (Split-Path $exe) } else { Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) }
  Say ("Basecamp started again. Open the Blockchain app: the node resumes by itself ({0})." -f $m.release) 'Green'
} else {
  Say 'Update installed. Start Basecamp yourself; the node resumes by itself.' 'Green'
}
Start-Sleep -Seconds 8
exit 0
