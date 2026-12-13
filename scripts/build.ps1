[CmdletBinding()]
param(
    [switch] $NoPublish,
    [switch] $WithWiki,
    [string] $CefArchive,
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
if ($WithWiki) {
    # Keep Chromium out of the game, launcher and normal build dependencies.
    $version = '156.0.34+g69a489b+chromium-156.0.8078.129'
    $filename = "cef_binary_${version}_windows64_minimal.tar.xz"
    $sha256 = 'FE7827C942D14B1871D21B25CC787650BFA8EB4C3F4B4F9E50A5C8B66642936E'
    $deps = Join-Path $build 'wiki-deps'
    $cef = Join-Path $deps 'cef'
    $wrapper = Join-Path $deps 'wrapper'
    $browser = Join-Path $build 'wiki-host'
    New-Item -ItemType Directory -Force -Path $deps | Out-Null
    if (!$CefArchive) {
        $CefArchive = Join-Path $deps $filename
        if (!(Test-Path -LiteralPath $CefArchive)) {
            $url = 'https://cef-builds.spotifycdn.com/' + $filename.Replace('+','%2B')
            Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile "$CefArchive.part"
            if ((Get-FileHash -LiteralPath "$CefArchive.part").Hash -ne $sha256) {
                throw 'Downloaded CEF archive failed SHA-256 verification.'
            }
            Move-Item -LiteralPath "$CefArchive.part" -Destination $CefArchive
        }
    }
    if ((Get-FileHash -LiteralPath $CefArchive).Hash -ne $sha256) {
        throw 'Expected the pinned Windows x64 minimal CEF archive.'
    }
    New-Item -ItemType Directory -Force -Path $cef | Out-Null
    & tar.exe -xf $CefArchive -C $cef --strip-components 1
    if ($LASTEXITCODE) { throw 'CEF extraction failed.' }
    $platform = @('-A', 'x64')
    if ($Generator) { $platform += @('-G', $Generator) }
    Invoke-CMake -S $cef -B $wrapper @platform -DUSE_SANDBOX=ON -DUSE_ATL=OFF
    Invoke-CMake --build $wrapper --target libcef_dll_wrapper --config Release --parallel 4
    $lib = Join-Path $wrapper 'libcef_dll_wrapper/Release/libcef_dll_wrapper.lib'
    Invoke-CMake -S "$root/wiki" -B $browser @platform "-DCEF_ROOT:PATH=$cef" "-DCEF_WRAPPER:FILEPATH=$lib"
    Invoke-CMake --build $browser --config Release
}
if (-not $NoPublish) {
    Invoke-CMake --install $build --config Release --prefix $dist
    if ($WithWiki) { Invoke-CMake --install $browser --config Release --prefix $dist }
}
