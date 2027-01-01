# Packs the built plugins into one setup program:
# Installer\build.ps1 [-Plugin build\plugin\Release\spektra] [-Plugin2025 build2025\plugin\Release\spektra\spektra.xdl64] [-Kompas build\bin\Release\octa.rtw] [-Worker build\bin\Release\octa_worker.exe] [-Out build\OctaSetup.exe]
param(
	[string]$Plugin = (Join-Path $PSScriptRoot '..\build\plugin\Release\spektra'),
	[string]$Plugin2025 = (Join-Path $PSScriptRoot '..\build2025\plugin\Release\spektra\spektra.xdl64'),
	[string]$Kompas = (Join-Path $PSScriptRoot '..\build\bin\Release\octa.rtw'),
	[string]$Worker = (Join-Path $PSScriptRoot '..\build\bin\Release\octa_worker.exe'),
	[string]$Out = (Join-Path $PSScriptRoot '..\build\OctaSetup.exe')
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$version = [regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(Octa VERSION ([0-9.]+)').Groups[1].Value
if (-not $version) { throw 'No version in CMakeLists.txt.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$studio = & $vswhere -products * -latest -property installationPath
$compiler = Join-Path $studio 'MSBuild\Current\Bin\Roslyn\csc.exe'
$framework = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'

$work = Join-Path (Split-Path $Out) 'setup'
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
$stage = New-Item -ItemType Directory -Force (Join-Path $work 'stage')
Copy-Item (Join-Path $Plugin '*') $stage -Recurse -Exclude '*.pdb', '*.lib', '*.exp', '*.ilk'
Copy-Item $Kompas, (Join-Path $root 'KompasPlugin\octa.xml'), (Join-Path $root 'LICENSE') $stage
Copy-Item (Join-Path $PSScriptRoot 'bitcount-OFL.txt'), (Join-Path $PSScriptRoot 'golos-OFL.txt') $stage
& (Join-Path $root 'Network\build.ps1') -Out (Join-Path $stage 'OctaNetwork.exe') | Out-Null
Copy-Item $Worker $stage
# Another ending, so that Cinema 4D 2024 does not try to load it.
Copy-Item $Plugin2025 (Join-Path $stage 'spektra.2025')
foreach ($name in 'spektra.xdl64', 'spektra.2025', 'spektra_engine.dll', 'slang-compiler.dll', 'octa.rtw', 'octa.xml', 'octa_worker.exe', 'OctaNetwork.exe') {
	if (-not (Test-Path (Join-Path $stage $name))) { throw "$name is missing in $Plugin." }
}
$payload = Join-Path $work 'payload.zip'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
# Entries with forward slashes, which older versions of CreateFromDirectory do not write.
$zip = [IO.Compression.ZipFile]::Open($payload, 'Create')
Get-ChildItem $stage -Recurse -File | ForEach-Object {
	$name = $_.FullName.Substring($stage.FullName.Length + 1).Replace('\', '/')
	[void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $_.FullName, $name, 'Optimal')
}
$zip.Dispose()

$product = Join-Path $work 'Product.cs'
@"
namespace Octa
{
static class Product
{
	public const string Version = "$version", Repository = "iaa2005/octa", Site = "https://iaa2005.github.io/octa/";
}
}
"@ | Set-Content $product -Encoding UTF8
# WPF finds fonts only in the resources that carry the name of the program.
$faces = Join-Path $work "$([IO.Path]::GetFileNameWithoutExtension($Out)).g.resources"
$writer = New-Object Resources.ResourceWriter $faces
$font = [IO.File]::OpenRead((Join-Path $PSScriptRoot 'bitcount.ttf'))
$writer.AddResource('bitcount.ttf', $font)
$writer.Generate()
$writer.Close()
$font.Close()
$references = 'WPF\PresentationFramework.dll', 'WPF\PresentationCore.dll', 'WPF\WindowsBase.dll', 'System.Xaml.dll', 'System.dll', 'System.Core.dll', 'System.Xml.dll',
	'System.Windows.Forms.dll', 'System.IO.Compression.dll', 'System.IO.Compression.FileSystem.dll' | ForEach-Object { '/reference:' + (Join-Path $framework $_) }
& $compiler /nologo /target:winexe /platform:x64 /optimize+ /langversion:latest "/out:$Out" "/win32icon:$(Join-Path $PSScriptRoot 'octa.ico')" "/win32manifest:$(Join-Path $PSScriptRoot 'setup.manifest')" `
	"/resource:$payload,payload.zip" "/resource:$faces" $references $product (Join-Path $PSScriptRoot 'Setup.cs') (Join-Path $PSScriptRoot 'Targets.cs') (Join-Path $PSScriptRoot 'Style.cs')
if ($LASTEXITCODE -ne 0) { throw 'The setup program could not be compiled.' }
Remove-Item $work -Recurse -Force
'{0}  {1:N1} MB  version {2}' -f (Resolve-Path $Out), ((Get-Item $Out).Length / 1MB), $version
