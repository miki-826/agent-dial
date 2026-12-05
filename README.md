# agent-dial

A desk companion for Claude Code on an **M5Stack StopWatch** (ESP32-S3, 466×466 round AMOLED), tethered over USB.

- An orange pixel critter runs across a side-scrolling meadow while Claude works; the orange ring shows progress through Claude's TODO list. When the task ends it heads home and rests.
- When Claude Code would ask for permission, the request appears on the watch: **blue (right) = allow, yellow (left) = deny**, or tap the on-screen buttons. No answer in 30 s → falls back to the normal prompt on the PC.
- Auto-allowed tool calls are never held up. Dangerous commands (`rm -rf`, `git push --force`, …) always go to the PC.
- Fail-safe: if the bridge or the watch is gone, Claude Code behaves exactly as without it.
- Full-screen pixel scene with the clock floating on top; a chime plays when an approval arrives.
- Swipe right for the settings menu (brightness, vibration, chime volume off/low/mid/high, approvals on watch or PC only, approval timeout 15/30/60 s, pomodoro). Settings are stored on the PC in `bridge/watch-settings.json` and echoed to the watch in every tick, so the firmware never writes flash.

```
Claude Code hooks ──► hooks/relay.mjs ──HTTP 127.0.0.1:17321──► bridge (Node/TS) ──NDJSON over USB serial──► firmware (ESP-IDF + LVGL)
```

| Path | What |
| --- | --- |
| `SPEC.md` | Full spec: states, policy, hook and serial protocol |
| `hooks/relay.mjs` | Hook relay (300 ms connect timeout, silent on failure) |
| `bridge/` | PC bridge: `npm install && npm run build && npm test`, run with `npm start` (`npm run mock` without hardware) |
| `firmware/` | ESP-IDF v6 project: `idf.py set-target esp32s3 build`, flash with `esptool write-flash @flash_args` from `build/` |

Hooks go in `~/.claude/settings.json`: `node <repo>/hooks/relay.mjs <Event>` for `UserPromptSubmit`, `PreToolUse`, `PermissionRequest` (timeout 60), `PostToolUse`, `Stop`, `Notification`.

The firmware keeps the stock partition layout (table at 0x10000) and never writes NVS.
