param(
    [string]$Binary,
    [string]$CodexCli,
    [string]$LarkCli = "$env:LOCALAPPDATA\Programs\LarkCLI\lark-cli.exe",
    [string]$Profile,
    [string]$AllowedSender,
    [string]$CodexHome = "$env:USERPROFILE\.codex",
    [switch]$GuideOnly,
    [switch]$NonInteractive,
    [switch]$NoBrowser
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$service = Join-Path $root 'temp\cpp-service'
$exe = Join-Path $service 'coposter.exe'
$config = Join-Path $service 'config.windows.json'
$guide = Join-Path $service 'CoPoster-Setup-Agent.md'
New-Item -ItemType Directory -Force -Path $service | Out-Null
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'setup-agent.md') -Destination $guide -Force
Write-Output $guide
if ($GuideOnly) { return }

function Read-SetupValue([string]$Label, [string]$Parameter) {
    if ($NonInteractive) { throw "Missing setup input. Supply -$Parameter. See $guide" }
    Read-Host $Label
}

Write-Host '1. 准备 Windows 版 CoPoster、Codex 和飞书 CLI。'
if (!$Binary) {
    if (Test-Path -LiteralPath $exe -PathType Leaf) { $Binary = $exe }
    else { $Binary = Read-SetupValue '输入 Windows 版 coposter.exe 的完整路径' 'Binary' }
}
if (!$CodexCli) {
    $package = Get-AppxPackage -Name OpenAI.Codex | Select-Object -First 1
    if ($package) { $CodexCli = Join-Path $package.InstallLocation 'app\resources\codex.exe' }
    else { $CodexCli = Read-SetupValue '输入 codex.exe 的完整路径' 'CodexCli' }
}
foreach ($file in $Binary, $CodexCli, $LarkCli) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "找不到程序 $file" }
}

if (!(Test-Path -LiteralPath $config)) {
    Write-Host '2. 在飞书发布 CodexPoster 应用，启用机器人、私聊收信权限和 im.message.receive_v1 长连接订阅。'
    Write-Host '首次使用该应用时，在飞书 CLI 运行 config init。已有配置可直接填写配置名。'
    if (!$Profile) { $Profile = Read-SetupValue '飞书 CLI 配置名' 'Profile' }
    if ([string]::IsNullOrWhiteSpace($Profile)) { throw '飞书 CLI 配置名不能为空' }
    if (!$AllowedSender) {
        try {
            $auth = & $LarkCli auth status --json --profile $Profile 2>$null | ConvertFrom-Json
            $AllowedSender = $auth.identities.user.openId
            if (!$AllowedSender) { $AllowedSender = $auth.userOpenId }
        } catch {}
        if (!$AllowedSender) {
            Write-Host '可用该配置运行 auth login，再从 auth status --json 查询你的 Open ID。'
            $AllowedSender = Read-SetupValue '你的飞书 Open ID（ou_ 开头）' 'AllowedSender'
        }
    }
    if ([string]::IsNullOrWhiteSpace($Profile) -or $AllowedSender -notmatch '^ou_[A-Za-z0-9_]+$') {
        throw '配置名或 Open ID 无效'
    }
    $bot = & $LarkCli api GET '/open-apis/bot/v3/info/' --as bot --profile $Profile | ConvertFrom-Json
    if (!$bot.ok -or !$bot.data.app_name) { throw '无法读取机器人身份，请核对飞书 CLI 配置和应用发布状态' }
    Write-Host "飞书应用 $($bot.data.app_name)"
    New-Item -ItemType Directory -Force -Path $service | Out-Null
    $setup = @{
        lark_cli = (Resolve-Path -LiteralPath $LarkCli).Path
        codex_cli = (Resolve-Path -LiteralPath $CodexCli).Path
        profile = $Profile
        allowed_sender = $AllowedSender
        sessions_directory = [IO.Path]::GetFullPath((Join-Path $CodexHome 'sessions'))
        control_directory = (Join-Path $service 'control')
        state_directory = (Join-Path $service 'events')
        groups = @{}
        auto_start_queued = $true
    }
    [IO.File]::WriteAllText($config, ($setup | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
}

Write-Host '3. 注册并启动 CoPoster 常驻服务和本机设置页。'
$user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive
$options = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 5 -RestartInterval (New-TimeSpan -Minutes 1)
$tasks = @{ CoPoster = '--service'; 'CoPoster Settings' = '--settings-task' }
foreach ($name in $tasks.Keys) {
    $task = Get-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
    $arguments = '"' + $config + '" ' + $tasks[$name]
    if ($task -and ($task.Actions.Execute -ne $exe -or $task.Actions.Arguments -ne $arguments)) {
        throw "任务名称已被其他程序占用 $name"
    }
}
if ((Resolve-Path -LiteralPath $Binary).Path -ne $exe) {
    if (Test-Path -LiteralPath $exe -PathType Leaf) { throw "已有 CoPoster 程序 $exe。请使用相同程序继续设置。" }
    Copy-Item -LiteralPath $Binary -Destination $exe
}
foreach ($name in $tasks.Keys) {
    if (!(Get-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue)) {
        $action = New-ScheduledTaskAction -Execute $exe -Argument ('"' + $config + '" ' + $tasks[$name]) -WorkingDirectory $root
        Register-ScheduledTask -TaskName $name -Action $action -Trigger $trigger -Principal $principal -Settings $options | Out-Null
    }
    if ((Get-ScheduledTask -TaskName $name).State -ne 'Running') {
        try { Start-ScheduledTask -TaskName $name }
        catch { Write-Warning "Windows Task Scheduler did not start $name. Checking current-session startup." }
    }
}
for ($attempt = 0; $attempt -lt 12; $attempt++) {
    if (!(@($tasks.Keys | Where-Object { (Get-ScheduledTask -TaskName $_).State -ne 'Running' }).Count)) { break }
    Start-Sleep -Milliseconds 250
}
# A background agent can run under the correct user before an interactive logon token is available to Task Scheduler.
$processes = @(Get-CimInstance Win32_Process -Filter "Name='coposter.exe'" | Where-Object {
    $_.ExecutablePath -eq $exe -and $_.CommandLine.Contains($config)
})
foreach ($name in $tasks.Keys) {
    $option = $tasks[$name]
    if ((Get-ScheduledTask -TaskName $name).State -eq 'Running' -or
        ($processes | Where-Object { $_.CommandLine.EndsWith(" $option") })) { continue }
    Write-Host "$name is starting in the current user session. The Windows logon task remains registered."
    Start-Process -FilePath $exe -ArgumentList @(('"' + $config + '"'), $option) -WorkingDirectory $root -WindowStyle Hidden
}
Write-Host '4. 在设置页的「飞书私聊设置」完成对话绑定和收发验证。'
& (Join-Path $PSScriptRoot 'open-settings.ps1') -NoBrowser:$NoBrowser
