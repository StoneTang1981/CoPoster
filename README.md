# CoPoster

CoPoster is a Windows-native C++ bridge between Codex Desktop and Feishu. It routes messages from a private Feishu group to its bound Codex conversation and sends the completed turn's final answer back to the same group. A direct chat with the CoPoster bot can also be bound to one dedicated Codex conversation.

## Requirements

- Windows, Git, Codex Desktop, and Lark CLI.
- A C++20 compiler. The default x64 Windows build script installs native MinGW-w64, CMake, and Ninja in a user-writable directory. The MSVC alternative uses Visual Studio and CMake. CMake uses a system installation of nlohmann/json or downloads it at configure time.
- A Feishu custom app with bot capability enabled and a matching local Lark CLI profile. Publish the `im.message.receive_v1` long-connection subscription and the permissions for the features you plan to use.

| Feature | Feishu configuration |
| --- | --- |
| Direct messages to the bot | `im:message.p2p_msg:readonly` |
| Ordinary group messages without an @mention | `im:message.group_msg` |
| Sending and verifying replies | Bot message send and message read permissions |
| Images and files | Message resource access |
| Refreshing the status card and responding to approvals | `card.action.trigger` callback and `enable_card_actions` in the local configuration |
| Adding the status card to the chat's Pin list | `im:message.pins:write_only` |
| Creating, updating, or disbanding groups | The corresponding chat permissions. Disbanding a group owned by the user also requires `im:chat:operate_as_owner`. |

## Build and set up

Run from the repository root in PowerShell as the signed-in Windows user.

```powershell
.\scripts\build-windows.ps1
.\scripts\setup-coposter.ps1 -Binary .\temp\build-mingw\coposter.exe
```

The default build uses the MSYS2 UCRT64 toolchain in the current user's profile. Use `-ToolchainDirectory` to choose another writable location without spaces. For the Visual Studio alternative, run `scripts\build-windows.ps1 -Toolchain MSVC` with Visual Studio C++ tools and CMake already installed, and pass `temp\build\Release\coposter.exe` to setup.

The setup script validates the bot identity, creates the local startup configuration, registers two Windows logon tasks, and opens [CoPoster Settings](http://127.0.0.1:18763/). The tasks run the native service and settings page under the current Windows account. Setup accepts explicit paths for Codex CLI and Lark CLI if they are installed outside their usual locations.

For agent-assisted setup, give the agent the [setup guide](scripts/setup-agent.md). The Markdown file includes the public clone URL and Windows build commands. You can also run `.\scripts\setup-coposter.ps1 -GuideOnly` to generate a shareable copy at `temp\cpp-service\CoPoster-Setup-Agent.md`.

To install the optional tray icon, copy the built `coposter-tray.exe` to `temp\cpp-service` and run `.\scripts\install-tray.ps1`. The tray opens settings and can restart the service. Windows Subsystem for Linux is not required.

## Bind a direct chat

1. Open **飞书私聊设置** (Feishu Direct Chat) in settings. Enter the ID of a local Codex conversation that has no Feishu group binding. For a new conversation, complete one turn in Codex Desktop first.
2. Generate the binding command and send it to the bot in a Feishu direct chat within 15 minutes.
3. After the bot confirms the binding, send a regular message. Settings reports successful verification once the actual Codex reply is read back from Feishu.

The direct chat has one dedicated conversation per installation. Sending `状态` (status) creates or refreshes a single overview card for all bindings, with conversation details collapsed by default. With card callbacks enabled, the **刷新** (Refresh) button updates the same message. CoPoster attempts to add the card to the chat's Pin list. After Feishu's 14-day card update window expires, send `状态` again to replace the card.

## Bind and use private groups

- **Manual binding is the default.** Use settings to create a private group or select an existing private group containing the configured user and the bot.
- **Automatic group creation is opt-in per Codex project.** The first eligible desktop answer after activation creates a group for that conversation. Existing groups are reused, Git worktrees are mapped to their project, and historical replies are skipped.
- **Confirmed handoffs can reuse a group.** Use **接续正式交接** (Resume a confirmed handoff) in settings or the local helper below. Ordinary forks retain the project's normal group creation behavior.
- **Desktop takeover pauses group delivery.** A desktop input pauses output to the group and sends a notice. The first regular Feishu message after a pause resumes delivery. The next message goes to Codex. `状态`, `/help`, `帮助`, and `命令` are read-only while paused.
- **Screenshots and files are supported.** CoPoster sends screenshots to Codex as images and supplies local paths for downloaded files. Each message can contain up to eight attachments, with a 25 MiB limit per attachment.
- **Progress, task control, and approvals are optional.** The settings page can enable a progress card and task control per group. `/steer <message>` and `/stop` require an App Server connection that can control the active turn. A desktop-owned turn may need to be controlled from Codex Desktop. Approval buttons apply to a single request.
- **Group appearance is configurable.** Groups default to the `Codex：` prefix and follow the Codex conversation title. Set `prefix`, `avatar_file`, or `follow_title` in `group_appearance` or a group's `appearance` object. To use a local default avatar, place an image you can use at `assets/codex.png`. If no image is supplied, CoPoster keeps the existing avatar.
- **Archiving preserves the group.** The settings page can permanently delete a conversation and disband its group. With `watch_desktop_deletions` enabled, the service can also disband the corresponding group after confirming a permanent deletion in Codex Desktop.
- **Disbanding a group in Feishu disconnects its route.** CoPoster stops delivery and keeps undelivered work in local diagnostics. The Codex conversation and work already submitted to Codex remain available. In CoPoster settings, use **手动重连** (Reconnect) beside the disconnected conversation. Enter an eligible private group ID or leave the field blank to create a new private group. The private status card also shows disconnected conversations. Reconnection preserves pause state and starts with new messages. Project auto-creation does not recreate a disbanded group.
- **Unbind a group without deleting the conversation.** Use **解除绑定** (Unbind) in CoPoster settings or the interactive private status card. CoPoster records the removal and stops using the old route. Project auto-creation skips that conversation until you explicitly bind it again in settings. The Codex conversation and Feishu group histories are preserved.

## Reuse a group after a Codex handoff

Before starting a formal Codex handoff, reserve the old conversation's group in settings or run:

```powershell
.\scripts\record-handoff.ps1 -Action Prepare -SourceThread '<old-id>'
```

After the official handoff reports success, submit the old and new IDs. An agent should wait for the official operation result before using `Confirm`. If supplied, `-OperationId` records the identifier reported by Codex.

```powershell
.\scripts\record-handoff.ps1 -Action Confirm -SourceThread '<old-id>' -DestinationThread '<new-id>'
```

The service checks the new conversation's lineage and both Codex records, waits for the old message queue to clear, then moves the same Feishu group to the new conversation. The group history and pause state carry over. Earlier desktop answers are skipped. Permanently deleting the old Codex conversation cannot disband the transferred group.

If the original group has already been disbanded, the handoff carries the disconnected status to the new conversation. Reconnect from the new conversation's settings entry when ready.

Use `-Action Cancel -SourceThread '<old-id>'` if the handoff fails or is abandoned. An unconfirmed reservation expires after 15 minutes. Codex's local fork metadata also appears on ordinary forks, so handoffs performed outside this workflow need an explicit confirmation. Submit it before the new conversation gets a separate group.

## Local configuration

The setup script creates `temp\cpp-service\config.windows.json`. The service and settings use the same configuration. The principal fields are `profile`, `lark_cli`, `codex_cli`, `allowed_sender`, `sessions_directory`, `control_directory`, `state_directory`, and `groups`. Lark CLI manages its own credentials.

On Windows, when `codex_cli` points to the Microsoft Store copy of Codex, CoPoster looks up the installed Codex package before opening each App Server connection. Store updates can move the executable to a new versioned folder without requiring a configuration edit. Custom CLI paths continue to select the configured executable.

Message records and diagnostics are stored locally. CoPoster deduplicates by Feishu message ID and checks Codex's queue or history before retrying a submission with an uncertain outcome. In settings, **运行诊断** (Run Diagnostics) shows recent delivery status and can retry eligible failures.

CoPoster is an independent project.

## Contributing

Fork the repository and open a pull request against `main`. The repository owner reviews the latest commit and merges the pull request manually after the `coposter/owner-review` check passes. A new commit requires a new approval. GitHub Actions refreshes the check periodically. After reviewing, the owner can also comment `/refresh-review` to request an immediate refresh.
