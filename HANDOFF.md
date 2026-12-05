# Handoff (2026-12-05) — claude-watch-console

Status: working end to end on the real StopWatch (COM15).

- firmware/: ESP-IDF v6.0.3, flashed. Scene = orange Claude critter (main/scene.c, 80x40 pixel art x4):
  meadow run (WORKING), stroll + bubble (THINKING), stop + "?"/"!" (APPROVAL/ALERT),
  home hop (DONE), home rest Zzz (IDLE), dark home (DETACHED). Ring = TODO progress (orange) or sweep.
  Keys debounced; 500 ms input guard after each approval appears (fixed a bounce that auto-allowed).
- bridge/: 21 tests pass (`npm test`). Approval moved from PreToolUse to PermissionRequest, so
  auto-allowed calls never wait; danger (mode A) still forces "ask" on PreToolUse. Progress from
  TodoWrite / TaskCreate / TaskUpdate (src/progress.ts).
- Hooks installed in ~/.claude/settings.json (backup: settings.json.bak-before-claude-watch).
- Autostart: %APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\claude-watch-bridge.vbs
  (= bridge/start-hidden.vbs, log bridge/bridge.log). Status: http://127.0.0.1:17321/status

Build: python on PATH is 3.14 now; put Python312 first before export.ps1, then `idf.py build` in firmware/.
Flash (stop the bridge first, it holds COM15): firmware/build → esptool write-flash @flash_args.
Restore Muse: flash muse-gadget-sdk/esp32/build-muse-stopwatch-ja with @flash_args (same partition table; NVS untouched).
Uninstall: remove the relay.mjs entries from settings.json (or restore the .bak) and delete the Startup .vbs.
