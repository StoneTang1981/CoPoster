$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$exe = Join-Path $root 'temp\cpp-service\coposter-tray.exe'
$launcher = Join-Path $root 'scripts\open-settings.ps1'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Build the CoPoster tray executable first: $exe" }
$name = 'CoPoster Tray'
$user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$argument = '"' + $launcher + '"'
$registered = Get-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
if ($registered -and ($registered.Actions.Execute -ne $exe -or $registered.Actions.Arguments -ne $argument)) {
    throw "An unrelated task already uses the name $name"
}
if (-not $registered) {
    $action = New-ScheduledTaskAction -Execute $exe -Argument $argument -WorkingDirectory $root
    $trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
    $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive
    $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $name -Action $action -Trigger $trigger -Principal $principal -Settings $settings | Out-Null
}
if ((Get-ScheduledTask -TaskName $name).State -ne 'Running') { Start-ScheduledTask -TaskName $name }
