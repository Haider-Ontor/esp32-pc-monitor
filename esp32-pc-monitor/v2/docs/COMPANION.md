# Companion (P4Deck.exe)

## Install

Run `P4Deck.exe` and click **Yes**, then accept the Windows admin prompt. It:

1. copies itself to `C:\Program Files\P4Deck\`
2. creates `C:\ProgramData\P4Deck\` (config and log), writable by normal users
3. registers the scheduled task **P4Deck**: at your logon, run elevated with no window and no time limit, also on battery
4. starts it right away

Command-line equivalents:

| Command | Effect |
|---------|--------|
| `P4Deck.exe --install` | Install or upgrade (re-run a newer exe to upgrade) |
| `P4Deck.exe --uninstall` | Remove the task and stop it. Config and log are kept. |
| `P4Deck.exe --run` | Run in the foreground (what the task does) |
| `P4Deck.exe --selftest <dir>` | Dump icons, mixer and outputs for debugging |

## Tray menu

The tray icon has: connection status, **Edit launchers…**, **Reload launchers**, **Open log** and **Exit**.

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

The SYSTEM page's Claude tile shows the same numbers as Claude Code's `/usage`: the rolling 5-hour session window and the 7-day weekly window.

- It reads the OAuth login that **Claude Code** stores in `%USERPROFILE%\.claude\.credentials.json`, or `%CLAUDE_CONFIG_DIR%` if set.
- The token is sent only to `https://api.anthropic.com/api/oauth/usage`, once a minute.
- This endpoint is what Claude Code itself uses. It isn't a documented public API and may change.

| Tile shows | Meaning |
|------------|---------|
| `no login` | No Claude Code login on this PC. Run `claude` once and sign in. |
| `open Claude` | The token has expired. Running Claude Code refreshes it. |
| `offline` / `HTTP nnn` | Network or API error. The details are in the log. |

## Log

`C:\ProgramData\P4Deck\p4deck.log` records connects and disconnects, launcher failures, icon failures and Claude-usage errors. It resets itself at 512 KB.
