param([string]$Config)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$service = Join-Path $root 'temp\cpp-service'
if (!$Config) { $Config = Join-Path $service 'config.windows.json' }
$configPath = (Resolve-Path -LiteralPath $Config).Path
$exe = Join-Path $service 'coposter.exe'
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Build the Windows CoPoster executable first: $exe" }
$process = Start-Process -FilePath $exe -ArgumentList @(('"' + $configPath + '"'), '--service') `
    -WorkingDirectory $root -WindowStyle Hidden -PassThru -Wait
exit $process.ExitCode
