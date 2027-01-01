# Compiles Octa Network with the compiler of Visual Studio:
# Network\build.ps1 [-Out build\bin\Release\OctaNetwork.exe]
param([string]$Out = (Join-Path $PSScriptRoot '..\build\bin\Release\OctaNetwork.exe'))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$version = [regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(Octa VERSION ([0-9.]+)').Groups[1].Value
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$studio = & $vswhere -products * -latest -property installationPath
$compiler = Join-Path $studio 'MSBuild\Current\Bin\Roslyn\csc.exe'
$framework = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$work = New-Item -ItemType Directory -Force (Join-Path (Split-Path $Out) 'network_build')
$product = Join-Path $work 'Product.cs'
"namespace Octa { static class Product { public const string Version = `"$version`"; } }" | Set-Content $product -Encoding UTF8
# WPF finds fonts only in the resources that carry the name of the program.
$faces = Join-Path $work "$([IO.Path]::GetFileNameWithoutExtension($Out)).g.resources"
$writer = New-Object Resources.ResourceWriter $faces
$font = [IO.File]::OpenRead((Join-Path $root 'Installer\bitcount.ttf'))
$writer.AddResource('bitcount.ttf', $font)
$writer.Generate()
$writer.Close()
$font.Close()
$references = 'WPF\PresentationFramework.dll', 'WPF\PresentationCore.dll', 'WPF\WindowsBase.dll', 'System.Xaml.dll', 'System.dll', 'System.Core.dll', 'System.Xml.dll', 'System.Drawing.dll', 'System.Security.dll',
	'System.Windows.Forms.dll', 'System.Web.Extensions.dll' | ForEach-Object { '/reference:' + (Join-Path $framework $_) }
& $compiler /nologo /target:winexe /platform:x64 /optimize+ /langversion:latest "/out:$Out" "/win32icon:$(Join-Path $root 'Installer\octa.ico')" "/win32manifest:$(Join-Path $root 'Installer\setup.manifest')" `
	"/resource:$faces" $references $product (Join-Path $PSScriptRoot 'Program.cs') (Join-Path $PSScriptRoot 'Service.cs') (Join-Path $PSScriptRoot 'Window.cs') (Join-Path $root 'Installer\Style.cs')
if ($LASTEXITCODE -ne 0) { throw 'Octa Network could not be compiled.' }
Remove-Item $work -Recurse -Force
"$Out  version $version"
