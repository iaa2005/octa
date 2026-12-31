# Makes the materials in Library\ambientcg visible to Cinema 4D: a link in its preferences, no copy.
#   Tools\link_library.ps1 [-Version 2024]
param([string]$Version = '2024')
$source = (Resolve-Path (Join-Path $PSScriptRoot '..\Library\ambientcg')).Path
Get-ChildItem (Join-Path $env:APPDATA 'Maxon') -Directory | Where-Object { $_.Name -match "Cinema 4D ${Version}_[0-9A-F]+$" } | ForEach-Object {
	# An earlier version of this script put the link one level too high. Only the link goes, not its target.
	$old = Join-Path $_.FullName 'spektra_library'
	$oldLink = Join-Path $old 'ambientcg'
	if ((Test-Path $oldLink) -and (Get-Item $oldLink).LinkType -eq 'Junction') { [IO.Directory]::Delete($oldLink, $false) }
	if ((Test-Path $old) -and -not (Get-ChildItem $old -Force)) { [IO.Directory]::Delete($old, $false) }
	$library = Join-Path $_.FullName 'prefs\spektra_library'
	$link = Join-Path $library 'ambientcg'
	[void](New-Item -ItemType Directory -Force $library)
	if (Test-Path $link) { "Already there: $link" }
	else { [void](New-Item -ItemType Junction -Path $link -Target $source); "Linked: $link -> $source" }
}
