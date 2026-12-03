# Set up CoPoster on Windows

Use this guide when the user asks you to install CoPoster and connect a dedicated Codex conversation to Feishu. Complete and verify each step in order. Ask the user to handle sign-in, confirm their Feishu app and dedicated conversation, and send the pairing and test messages.

## 1. Check the local prerequisites

- Find the repository root containing `CMakeLists.txt` and `scripts\setup-coposter.ps1`. If this guide is in `temp\cpp-service`, the repository root is two levels above it.
- Verify Codex Desktop, the native Windows `coposter.exe`, and Lark CLI. Use the README to build CoPoster if needed. The setup script can detect the default Codex and Lark CLI installations, or accept explicit paths.
- Preserve any existing startup configuration, group bindings, and pause states. The setup script validates existing task targets before reusing them.

## 2. Check the Feishu app

- Confirm the intended bot and local Lark CLI profile with the user.
- Verify that the Feishu app has bot capability, the `im:message.p2p_msg:readonly` scope, and a published `im.message.receive_v1` long-connection subscription.
- If sign-in is needed, ask the user to complete it in Lark CLI. Credentials stay in the CLI. Setup can read the user's app-specific Open ID from an existing login, or accept a user-confirmed `ou_` ID via `-AllowedSender`.

## 3. Start CoPoster

From the repository root, run the following using the agent's background PowerShell tool. Substitute the user's Lark CLI profile.

```powershell
& .\scripts\setup-coposter.ps1 -NonInteractive -NoBrowser -Profile '<profile>'
```

Provide `-Binary`, `-CodexCli`, `-LarkCli`, or `-CodexHome` if the default paths do not apply. A newly compiled executable can be supplied from `temp\build\Release\coposter.exe` using `-Binary`.

Check `http://127.0.0.1:18763/health`. Confirm that `platform` is `windows`, `running` is `true`, and `listener_ready` is `true`. Allow a short retry window for the initial Feishu connection.

## 4. Bind and test the direct chat

1. Ask the user to select a local Codex conversation that has no Feishu group binding. A new conversation needs one completed desktop turn first. In a project with automatic group creation enabled, a projectless conversation is suitable for the dedicated direct chat.
2. Help the user find the conversation ID and enter it in [Feishu Direct Chat settings](http://127.0.0.1:18763/#feishu-private). Generate a binding command and ask the user to send it to the bot's direct chat within 15 minutes.
3. After the binding confirmation arrives, ask the user to send a short ordinary message in the same direct chat. Confirm that its original text arrived in the selected Codex conversation, the final reply returned to Feishu, and settings shows verified delivery.
4. If a direct chat is already bound, verify that it points to the intended conversation before testing. Leave an existing binding in place if it points elsewhere and report the current target.

Report the service, Feishu listener, binding, and end-to-end message verification separately. Identify any step still pending.
