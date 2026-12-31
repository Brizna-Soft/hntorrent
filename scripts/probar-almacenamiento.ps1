# Prueba local: no usa rastreadores ni conexiones fuera de este equipo.
param([string]$Build = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build-x64'))
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath
if (-not $vs) { throw 'No se encuentran las herramientas de C++ de Visual Studio 2022' }
$bin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
& (Join-Path $bin 'cmake.exe') --build $Build --config Release --target HNTorrent-storage-test --parallel
if ($LASTEXITCODE -ne 0) { throw 'No se pudo compilar la prueba de almacenamiento' }
& (Join-Path $bin 'ctest.exe') --test-dir $Build -C Release -R '^storage-policy$' --output-on-failure
if ($LASTEXITCODE -ne 0) { throw 'Fallo la prueba de almacenamiento' }
