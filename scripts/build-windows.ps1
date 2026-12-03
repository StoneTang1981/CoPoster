param(
    [ValidateSet('MinGW', 'MSVC')][string]$Toolchain = 'MinGW',
    [string]$ToolchainDirectory = (Join-Path $env:LOCALAPPDATA 'CoPoster\toolchains')
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path

function Invoke-BuildCommand([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with code $LASTEXITCODE" }
}

if ($Toolchain -eq 'MSVC') {
    $build = Join-Path $root 'temp\build'
    Invoke-BuildCommand 'cmake.exe' @('-S', $root, '-B', $build)
    Invoke-BuildCommand 'cmake.exe' @('--build', $build, '--config', 'Release')
    return
}

if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() -ne 'X64') {
    throw 'The MinGW route in this script requires x64 Windows. Use the MSVC route on other Windows architectures.'
}

$tools = [IO.Path]::GetFullPath($ToolchainDirectory)
if ($tools -match '\s') { throw 'Select a writable toolchain directory without spaces using -ToolchainDirectory.' }
$msys = Join-Path $tools 'msys64'
$bash = Join-Path $msys 'usr\bin\bash.exe'
if (!(Test-Path -LiteralPath $bash -PathType Leaf)) {
    if (Test-Path -LiteralPath $msys) { throw "An incomplete MSYS2 directory exists at $msys. Select another -ToolchainDirectory." }
    New-Item -ItemType Directory -Path $tools -Force | Out-Null
    $archive = Join-Path $tools 'msys2-base-x86_64-20261120.tar.xz'
    $digest = 'bd267f65e3656706d5e3b27d4f7d6c498e8ee3a54fcc3be200b7079bfc01f74a'
    if (!(Test-Path -LiteralPath $archive -PathType Leaf)) {
        Invoke-WebRequest -UseBasicParsing -Uri 'https://github.com/msys2/msys2-installer/releases/download/2026-11-20/msys2-base-x86_64-20261120.tar.xz' -OutFile $archive
    }
    if ((Get-FileHash -LiteralPath $archive).Hash -ne $digest) { throw "MSYS2 archive checksum mismatch: $archive" }
    Invoke-BuildCommand "$env:SystemRoot\System32\tar.exe" @('-xf', $archive, '-C', $tools)
}
$bin = Join-Path $msys 'ucrt64\bin'
$cmake = Join-Path $bin 'cmake.exe'
$gxx = Join-Path $bin 'g++.exe'
$ninja = Join-Path $bin 'ninja.exe'
$oldPath = $env:Path
$oldSystem = $env:MSYSTEM
try {
    $env:MSYSTEM = 'UCRT64'
    if (!(Test-Path -LiteralPath $cmake -PathType Leaf) -or
        !(Test-Path -LiteralPath $gxx -PathType Leaf) -or
        !(Test-Path -LiteralPath $ninja -PathType Leaf)) {
        Invoke-BuildCommand $bash @('-lc', 'pacman-key --init && pacman-key --populate msys2')
        Invoke-BuildCommand $bash @('-lc', 'pacman --noconfirm -Syu')
        Invoke-BuildCommand $bash @('-lc', 'pacman --noconfirm -Syu --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja')
    }
    $env:Path = "$bin;$oldPath"
    $build = Join-Path $root 'temp\build-mingw'
    Invoke-BuildCommand $gxx @('--version')
    Invoke-BuildCommand $cmake @('-S', $root, '-B', $build, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_CXX_COMPILER=$gxx", "-DCMAKE_MAKE_PROGRAM=$ninja")
    Invoke-BuildCommand $cmake @('--build', $build)
} finally {
    $env:Path = $oldPath
    $env:MSYSTEM = $oldSystem
}
