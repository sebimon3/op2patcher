[CmdletBinding()]
param(
    [switch] $NoPublish,
    [string] $BuildDirectory,
    [string] $DistDirectory,
    [string] $Generator
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

function Resolve-BuildPath([string] $Path, [string] $Default) {
    if (-not $Path) { $Path = $Default }
    if (-not [IO.Path]::IsPathRooted($Path)) { $Path = Join-Path $root $Path }
    [IO.Path]::GetFullPath($Path)
}

function Invoke-CMake {
    & cmake @args
    if ($LASTEXITCODE -ne 0) { throw "CMake exited with code $LASTEXITCODE." }
}

$build = Resolve-BuildPath $BuildDirectory 'build'
$dist = Resolve-BuildPath $DistDirectory 'dist'
$configure = @('-S', $root, '-B', $build, '-A', 'x64')
if ($Generator) { $configure += @('-G', $Generator) }
Invoke-CMake @configure
Invoke-CMake --build $build --config Release
if (-not $NoPublish) {
    Invoke-CMake --install $build --config Release --prefix $dist
}
