param([switch]$RestartService, [switch]$NoBrowser)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$directory = Join-Path $root 'temp\cpp-service'
$exe = Join-Path $directory 'coposter.exe'
$configPath = Join-Path $directory 'config.windows.json'
$url = 'http://127.0.0.1:18763/'
if ($RestartService) {
    $task = Get-ScheduledTask -TaskName CoPoster
    if ($task.Actions.Execute -ne $exe -or !$task.Actions.Arguments.Contains($configPath)) {
        throw 'The CoPoster task is not configured with the native executable'
    }
    if ($task.State -eq 'Running') {
        $processes = @(Get-CimInstance Win32_Process -Filter "Name='coposter.exe'" | Where-Object {
            $_.ExecutablePath -eq $exe -and $_.CommandLine.Contains($configPath) -and $_.CommandLine -match '--service$'
        })
        if ($processes.Count -ne 1) { throw 'Cannot identify the native CoPoster service process' }
        $config = Get-Content -Raw -Encoding UTF8 -LiteralPath $configPath | ConvertFrom-Json
        $request = Join-Path $config.control_directory 'stop-request.json'
        $draft = "$request.$PID.tmp"
        @{pid = $processes[0].ProcessId} | ConvertTo-Json -Compress | Set-Content -LiteralPath $draft -Encoding ascii
        Move-Item -LiteralPath $draft -Destination $request -Force
        Wait-Process -Id $processes[0].ProcessId -Timeout 30
        $written = Get-Content -Raw -LiteralPath $request -ErrorAction SilentlyContinue | ConvertFrom-Json
        if ($written.pid -eq $processes[0].ProcessId) { Remove-Item -LiteralPath $request }
    }
    for ($i = 0; $i -lt 20 -and (Get-ScheduledTask -TaskName CoPoster).State -eq 'Running'; $i++) {
        Start-Sleep -Milliseconds 250
    }
    if ((Get-ScheduledTask -TaskName CoPoster).State -ne 'Ready') { throw 'CoPoster task is not ready' }
    Start-ScheduledTask -TaskName CoPoster
    return
}

function Test-Settings {
    try { (Invoke-RestMethod -Uri ($url + 'health') -TimeoutSec 2).platform -eq 'windows' }
    catch { $false }
}
if (!(Test-Settings)) {
    $task = Get-ScheduledTask -TaskName 'CoPoster Settings'
    if ($task.Actions.Execute -ne $exe -or !$task.Actions.Arguments.Contains($configPath)) {
        throw 'The CoPoster Settings task is not configured with the native executable'
    }
    if ($task.State -ne 'Running') { Start-ScheduledTask -TaskName 'CoPoster Settings' }
    for ($i = 0; $i -lt 15 -and !(Test-Settings); $i++) { Start-Sleep -Milliseconds 300 }
    if (!(Test-Settings)) { throw 'CoPoster settings did not start' }
}
if (!$NoBrowser) { Start-Process $url }
