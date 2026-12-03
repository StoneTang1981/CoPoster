# Set up CoPoster on Windows

Use this guide when the user asks you to install CoPoster and connect a dedicated Codex conversation to Feishu. Complete and verify each step in order. Ask the user to handle sign-in, confirm their Feishu app and dedicated conversation, and send the pairing and test messages.

## 1. Get the source and build CoPoster

The source is the public GitHub repository [StoneTang1981/CoPoster](https://github.com/StoneTang1981/CoPoster). A fresh clone needs no GitHub account.

Reuse an existing checkout if its `origin` points to that repository and it contains `CMakeLists.txt` and `scripts\setup-coposter.ps1`. If this guide was generated in `temp\cpp-service`, look two levels up first. Preserve local changes and configuration. On a new device, use PowerShell from a writable workspace where the `CoPoster` directory is available, then run:

```powershell
git clone --branch main --single-branch https://github.com/StoneTang1981/CoPoster.git CoPoster
Set-Location .\CoPoster
```

Verify Codex Desktop and Lark CLI. For a fresh build on x64 Windows, use native MinGW-w64 (MSYS2 UCRT64). Run the build script as the current Windows user. It downloads a verified MSYS2 archive into a user-writable directory, installs GCC, CMake, and Ninja there, and builds the Windows executables. This route uses neither WSL nor the Visual Studio installer. If the default toolchain path contains spaces, pass `-ToolchainDirectory` with a writable path without spaces.

```powershell
& .\scripts\build-windows.ps1
$binary = '.\temp\build-mingw\coposter.exe'
if (!(Test-Path -LiteralPath $binary -PathType Leaf)) { throw "Build output missing: $binary" }
```

Continue when the build succeeds and the executable exists. For the MSVC alternative, use an existing Visual Studio installation with the **Desktop development with C++** workload and CMake on PATH. Run `& .\scripts\build-windows.ps1 -Toolchain MSVC` and use `temp\build\Release\coposter.exe`. Installing Visual Studio Build Tools may require a Windows administrator.

If CoPoster is already installed, keep its startup configuration, group bindings, pause states, and running executable. Use the installed executable to continue setup. Replace a running installation only when the user requests an upgrade.

## 2. Check the Feishu app

- Confirm the intended bot and local Lark CLI profile with the user.
- Verify that the Feishu app has bot capability, the `im:message.p2p_msg:readonly` scope, and a published `im.message.receive_v1` long-connection subscription.
- If sign-in is needed, ask the user to complete it in Lark CLI. Credentials stay in the CLI. Setup can read the user's app-specific Open ID from an existing login, or accept a user-confirmed `ou_` ID via `-AllowedSender`.

## 3. Start CoPoster

From the repository root, run the following using the agent's background PowerShell tool as the current Windows user. Substitute the user's Lark CLI profile. Setup registers logon tasks for that user. If Task Scheduler cannot start them immediately, setup starts the programs in the current user session. If local policy denies task registration, report that error to the user.

```powershell
& .\scripts\setup-coposter.ps1 -NonInteractive -NoBrowser -Profile '<profile>' -Binary $binary
```

Provide `-CodexCli`, `-LarkCli`, or `-CodexHome` if the default paths do not apply.

Check `http://127.0.0.1:18763/health`. Confirm that `platform` is `windows`, `running` is `true`, and `listener_ready` is `true`. Allow a short retry window for the initial Feishu connection.

## 4. Bind and test the direct chat

1. Ask the user to select a local Codex conversation that has no Feishu group binding. A new conversation needs one completed desktop turn first. In a project with automatic group creation enabled, a projectless conversation is suitable for the dedicated direct chat.
2. Help the user find the conversation ID and enter it in [Feishu Direct Chat settings](http://127.0.0.1:18763/#feishu-private). Generate a binding command and ask the user to send it to the bot's direct chat within 15 minutes.
3. After the binding confirmation arrives, ask the user to send a short ordinary message in the same direct chat. Confirm that its original text arrived in the selected Codex conversation, the final reply returned to Feishu, and settings shows verified delivery.
4. If a direct chat is already bound, verify that it points to the intended conversation before testing. Leave an existing binding in place if it points elsewhere and report the current target.

Report the service, Feishu listener, binding, and end-to-end message verification separately. Identify any step still pending.
