# Unit test of the updater's build comparison (Update-LogosBlockchain.ps1, Compare-UiBuild).
# Run:  pwsh -NoProfile -File tests/updater_build_test.ps1      (or powershell.exe)
# It extracts the function from the shipped script, so the test cannot drift from it.
$script = Join-Path $PSScriptRoot '..\src\qml\updater\Update-LogosBlockchain.ps1'
$ast = [System.Management.Automation.Language.Parser]::ParseFile($script, [ref]$null, [ref]$null)
$fn = $ast.Find({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Compare-UiBuild' }, $true)
if (-not $fn) { 'FAIL Compare-UiBuild not found'; exit 2 }
. ([scriptblock]::Create($fn.Extent.Text))
$fails = 0
function T([string]$name, $got, $want) { if ($got -eq $want) { "PASS $name" } else { "FAIL $name (got $got, want $want)"; $script:fails++ } }
# offered = the banner would show: only when the installed build is older than the release (or unknown).
function Offered([string]$inst, [string]$rel) { $c = Compare-UiBuild $inst $rel; return -not ($c -eq 'newer' -or $c -eq 'equal') }
T 'installed windows.6 vs manifest windows.5 = no banner' (Offered '0.4.0-windows.6' 'v0.4.0-windows.5') $false
T 'installed windows.5 vs manifest windows.6 = banner'    (Offered '0.4.0-windows.5' 'v0.4.0-windows.6') $true
T 'equal = no banner'                                     (Offered '0.4.0-windows.6' 'v0.4.0-windows.6') $false
T 'windows.7 vs windows.5 = no banner'                    (Offered '0.4.0-windows.7' 'v0.4.0-windows.5') $false
T 'windows.9 vs windows.10 = banner (numeric, not text)'  (Offered '0.4.0-windows.9' 'v0.4.0-windows.10') $true
T 'windows.10 vs windows.9 = no banner'                   (Offered '0.4.0-windows.10' 'v0.4.0-windows.9') $false
T 'newer base 0.4.1 vs 0.4.0-windows.9 = no banner'       (Offered '0.4.1-windows.1' 'v0.4.0-windows.9') $false
T 'windows.8 (0.4.0) vs 0.4.1-windows.1 = banner'          (Offered '0.4.0-windows.8' 'v0.4.1-windows.1') $true
T 'windows.5 Latest vs 0.4.1-windows.1 = banner'          (Offered '0.4.0-windows.5' 'v0.4.1-windows.1') $true
T '0.4.1-windows.1 vs Latest 0.4.0-windows.5 = no banner' (Offered '0.4.1-windows.1' 'v0.4.0-windows.5') $false
T '0.4.1-windows.1 vs 0.4.1-windows.2 = banner'           (Offered '0.4.1-windows.1' 'v0.4.1-windows.2') $true
T 'older base 0.3.5 vs 0.4.0-windows.1 = banner'          (Offered '0.3.5-windows.17' 'v0.4.0-windows.1') $true
T 'unparsable installed = banner as before'               (Offered 'dev' 'v0.4.0-windows.5') $true
T 'unparsable release = banner as before'                 (Offered '0.4.0-windows.6' 'latest') $true
T '0.4.1-windows.5 vs v0.4.1-windows.4 = no banner'       (Offered '0.4.1-windows.5' 'v0.4.1-windows.4') $false
T '0.4.1-windows.5 vs v0.4.1-windows.5 = no banner'       (Offered '0.4.1-windows.5' 'v0.4.1-windows.5') $false
T '0.4.1-windows.5 vs v0.4.1-windows.6 = banner'          (Offered '0.4.1-windows.5' 'v0.4.1-windows.6') $true
T '0.4.4+windows.1 vs v0.4.4-windows.1 = no banner'       (Offered '0.4.4+windows.1' 'v0.4.4-windows.1') $false
T 'compare words'                                         ((Compare-UiBuild '0.4.0-windows.6' 'v0.4.0-windows.5'), (Compare-UiBuild '0.4.0-windows.5' 'v0.4.0-windows.6'), (Compare-UiBuild '0.4.0-windows.6' 'v0.4.0-windows.6') -join ',') 'newer,older,equal'
if ($fails) { "FAILED ($fails)"; exit 1 } else { 'ALL PASS' }
