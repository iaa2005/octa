# Runs tests inside a Cinema 4D of its own and prints their logs.
#   Tests\c4d\run.ps1 [-Tests basics,scene] [-Cinema4D "P:\Maxon Cinema 4D 2024"] [-Seconds 170]
param(
	[string]$Tests = 'basics,scene,passes,nodes,octane',
	[string]$Cinema4D = 'P:\Maxon Cinema 4D 2024',
	[string]$Build = (Join-Path $PSScriptRoot '..\..\build'),
	[int]$Seconds = 170,
	[string]$Configuration = 'Release',
	[string]$Folder = $PSScriptRoot
)
if (Get-Process | Where-Object { $_.ProcessName -like 'Cinema 4D*' }) { 'Close the running Cinema 4D first.'; exit 1 }
$Build = (Resolve-Path $Build).Path
$done = Join-Path $Build 'c4d_done'
Remove-Item $done -ErrorAction SilentlyContinue
$names = $Tests.Split(',')
foreach ($name in $names) { Remove-Item (Join-Path $Build "c4d_$name.log") -ErrorAction SilentlyContinue }
$env:SPEKTRA_TEST_FOLDER = $Folder
$env:SPEKTRA_TEST_OUTPUT = $Build
$env:SPEKTRA_TESTS = $Tests
# Preferences of their own keep an installed Octa, and everything else somebody has added, out of the tests.
$modules = @('"g_additionalModulePath=' + $Build + '\plugin\' + $Configuration + ';' + $PSScriptRoot + '\autotest"', ('"g_prefsPath=' + $Build + '\c4d_prefs"'))
$process = Start-Process -FilePath (Join-Path $Cinema4D 'Cinema 4D.exe') -ArgumentList $modules -PassThru
$end = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $end -and -not $process.HasExited -and -not (Test-Path $done)) { Start-Sleep -Milliseconds 300 }
if (-not (Test-Path $done)) { "Not finished after $Seconds seconds." }
$failed = $false
foreach ($name in $names) {
	"== $name"
	$log = Join-Path $Build "c4d_$name.log"
	if (Test-Path $log) { Get-Content $log; $failed = $failed -or -not (Select-String -Path $log -Pattern '^RESULT PASSED' -Quiet) }
	else { 'no log'; $failed = $true }
}
if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force; [void]$process.WaitForExit(15000) }
exit [int]$failed
