# Companion (P4Deck.exe)

## Install

Run `P4Deck.exe` and click **Yes**, then accept the Windows admin prompt. It:

1. copies itself to `C:\Program Files\P4Deck\`
2. creates `C:\ProgramData\P4Deck\` (config and log), writable by normal users
3. registers P4 Deck as Claude Code's status line (see *Claude limits* below)
4. registers the scheduled task **P4Deck**: at your logon, run elevated with no window and no time limit, also on battery
5. starts it right away

Command-line equivalents:

| Command | Effect |
|---------|--------|
| `P4Deck.exe --install` | Install or upgrade (re-run a newer exe to upgrade) |
| `P4Deck.exe --uninstall` | Remove the task and stop it. Config and log are kept. |
| `P4Deck.exe --run` | Run in the foreground (what the task does) |
| `P4Deck.exe --selftest <dir>` | Dump icons, mixer and outputs for debugging |
| `P4Deck.exe --statusline[-tee]` | Claude Code status line mode (registered by the installer) |

## Tray menu

The tray icon has: connection status (with the link, USB or Bluetooth), **Edit launchers…**, **Reload launchers**, **Save screenshots**, **Update firmware…**, **Open log** and **Exit**.

**Update firmware…** sends a firmware image to the board over whichever link is up. Pick `p4_deck.bin` (the app binary from the release or `firmware/build/`, not the merged flash image; the companion refuses anything else). It takes about 30 s over USB and about 65 s over Bluetooth; the board shows progress, restarts into the new firmware and reconnects. Copying the file to `C:\ProgramData\P4Deck\firmware.bin` does the same (the file is deleted afterwards).

## Finding the board

Over USB the companion opens the `303A:4D44` HID interface with 65-byte reports. Over Bluetooth it opens the 65-byte collection of the paired device Windows calls **P4 Deck**, raises that handle's input queue from 32 to 512 reports (Bluetooth has no flow control, and Windows drops reports when the queue is full), and checks every screenshot's size, re-requesting a damaged one. USB wins whenever both are present.

**Save screenshots** has the board capture each page from its own frame buffer and writes `system.png`, `control.png`, `audio.png` and `claude.png` (800×480) to `C:\ProgramData\P4Deck\screenshots\`. Creating an empty file named `screenshots.request` in `C:\ProgramData\P4Deck\` does the same, which is handy from scripts.

## config.json

`C:\ProgramData\P4Deck\config.json`

```json
{
  "version": 2,
  "launchers": [
    { "id": "firefox",   "label": "Firefox",   "target": "app:Firefox" },
    { "id": "whatsapp",  "label": "WhatsApp",  "target": "app:WhatsApp" },
    { "id": "terminal",  "label": "Terminal",  "target": "app:Terminal" },
    { "id": "calc",      "label": "Calculator","target": "app:Calculator" },
    { "id": "downloads", "label": "Downloads", "target": "shell:Downloads" },
    { "id": "settings",  "label": "Settings",  "target": "app:Settings" },
    { "id": "claude",    "label": "Claude",    "target": "app:Claude" },
    { "id": "explorer",  "label": "This PC",   "target": "shell:MyComputerFolder" }
  ]
}
```

| Field | Required | Meaning |
|-------|----------|---------|
| `id` | yes | What the board sends back (`ACTION:<id>`). Must be unique. |
| `label` | yes | Text under the icon. About 14 characters fit. |
| `target` | yes | `app:<Start menu name>` (exact or prefix match, Store apps included); an exe, folder or file path (`%ENVVARS%` expand); `shell:<folder>`; or a URI such as `https://…` or `ms-settings:` |
| `args` | no | Command-line arguments. The app then starts directly, and therefore elevated. |
| `icon` | no | Override the icon source: a path, `app:<name>`, `shell:AppsFolder\<AppID>`, or `file.dll,index` |

At most 8 launchers are shown. Save, then choose **Reload launchers** in the tray menu. The board redraws within a second.

A v1-format config is backed up to `config.json.v1.bak` and replaced with the defaults above.

## Claude limits

The CLAUDE page shows the rolling 5-hour session window and the 7-day weekly window, the same numbers Claude Code's `/usage` shows, plus the model and context-window use of your latest Claude Code session.

**How the numbers get there.** Claude Code runs a [status line command](https://code.claude.com/docs/en/statusline) after each reply and passes it JSON that, on Pro, Max and Ultra plans, includes `rate_limits`. The installer registers P4 Deck as that command in `%USERPROFILE%\.claude\settings.json`:

```
'C:/Program Files/P4Deck/P4Deck.exe' --statusline-tee | <your previous status line command>
```

- `--statusline-tee` saves the limits to `C:\ProgramData\P4Deck\claude.json` and passes the input through unchanged, so a status line you already had keeps working. With no previous status line, P4 Deck uses `--statusline` and prints a short line such as `Claude 5h 34% · 7d 61%`.
- P4 Deck never reads or stores a Claude login or token, and makes no requests to Anthropic.
- Your previous setting is saved in `C:\ProgramData\P4Deck\statusline.previous.json`, and `settings.json` is backed up to `settings.json.p4deck.bak`. `P4Deck.exe --uninstall` puts the old status line back.
- Claude Code reads `settings.json` when a session starts, so sessions that were already open before the install don't report.
- Only Claude Code running in a terminal (the `claude` command, also inside VS Code or JetBrains terminals) runs a status line. Claude Code sessions in the Claude **desktop app** don't, so they never update the page. Hooks don't receive these numbers either, so a status line is the only official source.

| Page shows | Meaning |
|------------|---------|
| `Waiting for Claude Code` | No report yet. Start a Claude Code session and send a message. |
| `Last report hh:mm` | When Claude Code last reported. Older numbers stay valid until their reset time; after a reset the gauge shows 0%. |

## Log

`C:\ProgramData\P4Deck\p4deck.log` records connects and disconnects, launcher and icon failures, Claude usage state changes and screenshots. It resets itself at 512 KB.
