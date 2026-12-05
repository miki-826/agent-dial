# Task: implement the PC side (hooks/relay.mjs + bridge/) of claude-watch-console

Read `SPEC.md` first; it is the contract. You own ONLY these paths:
`hooks/relay.mjs`, `bridge/**` (package.json, tsconfig.json, config.json, src/**, test/**, README section in bridge/README.md).
Do NOT touch: `SPEC.md`, `firmware/**`, `TASK_*.md`, anything outside this repo, and never edit `~/.claude/settings.json` (Claude installs the hooks later).

Environment: Windows 11, Node v24, npm. TypeScript compiled with `tsc` to `bridge/dist/`; run with `node dist/index.js`.
Dependencies allowed: `serialport` (for USB), `typescript`, `@types/node`. Tests with Node's built-in `node:test` on the compiled JS (`npm test` = build + `node --test dist/test`). No other runtime deps.

## hooks/relay.mjs (plain ESM, no deps)
- Usage: `node relay.mjs <EventName>`. Read all of stdin (the hook's JSON).
- POST it to `http://127.0.0.1:17321/hook/<EventName>` with `Content-Type: application/json`.
- Connection must fail fast: if the TCP connect does not succeed within 300 ms (refused, timeout), print nothing and exit 0.
- Once connected, wait for the response up to 44 s for PreToolUse, 4 s for other events. On any error/timeout: print nothing, exit 0.
- If the response body is non-empty, write it to stdout exactly once. Always exit 0. Never write to stderr on failure.

## bridge (Node/TS)
`src/index.ts` (entry, flags `--mock`, `--port COMx`), `src/httpServer.ts`, `src/policy.ts`, `src/approvalQueue.ts`, `src/serialManager.ts`, `config.json`.

HTTP: listen on 127.0.0.1:17321 only. `POST /hook/:event` body = Claude Code hook input JSON (fields: `session_id`, `cwd`, `hook_event_name`, `tool_name`, `tool_input`, `message`, `prompt`...). Response: 200 with body = JSON string to print on stdout, or empty body. `GET /status` returns JSON {connected, port, muted, queue}.

Event handling:
- Every event: remember `project = basename(cwd)` (for tick).
- `UserPromptSubmit` → send `{"type":"state","state":"THINKING"}`; respond empty.
- `PreToolUse` → policy.classify(tool_name, tool_input):
  - `auto` → send state WORKING {tool, detail}; respond empty.
  - `danger` with dangerMode "A" (default) → send state WORKING with detail prefixed "⚠ " and a `{"type":"state","state":"ALERT","detail":"Dangerous: <detail> (decide on PC)"}`; respond with permissionDecision "ask" (reason "Dangerous operation - confirm on PC").
  - `approve`, or `danger` with dangerMode "B" → if muted or watch not connected → respond "ask" immediately. Otherwise enqueue an approval (id `req_<n>`), FIFO: only the head is sent to the watch as `approval_req` {id, tool, detail, danger, timeout:30}. Wait for `approval_res` with the same id: decision allow/deny → respond with that decision (reason "Approved via StopWatch" / "Denied via StopWatch"). After 30 s: send `approval_cancel` {id, reason:"timeout"}, respond "ask". Then send the next queued request.
- `PostToolUse` → state WORKING {tool, detail}; respond empty.
- `Stop` → state DONE {detail:"Task finished"}; respond empty.
- `Notification` → state ALERT {detail: message}; respond empty.
- PreToolUse response JSON: `{"hookSpecificOutput":{"hookEventName":"PreToolUse","permissionDecision":"<allow|deny|ask>","permissionDecisionReason":"..."}}`.

Detail text: Bash → `tool_input.command`; Edit/Write/MultiEdit/Read/NotebookEdit → `file_path` made relative to cwd when inside it; Glob/Grep → pattern; WebFetch → url; others → compact JSON of tool_input. Collapse whitespace/newlines to single spaces. Every NDJSON line sent must be ≤ 1024 UTF-8 bytes: truncate `detail` by bytes (never split a multibyte char), append "…".

policy.ts with config.json:
```json
{ "port": "auto", "baudRate": 115200, "dtr": false, "rts": false,
  "dangerMode": "A", "approvalTimeoutSec": 30,
  "autoTools": ["Read","Glob","Grep","LS","TodoRead","TodoWrite","WebSearch","WebFetch","NotebookRead","Task","Agent","ToolSearch","Skill"],
  "approveTools": ["Bash","PowerShell","Edit","Write","MultiEdit","NotebookEdit"],
  "approveMcpPrefix": "mcp__",
  "dangerPatterns": ["rm\\s+-[a-zA-Z]*r[a-zA-Z]*f|rm\\s+-[a-zA-Z]*f[a-zA-Z]*r", "git\\s+push\\b.*(--force|-f\\b)", "git\\s+reset\\s+--hard", "chmod\\s+(-R\\s+)?777", "(curl|wget)[^|]*\\|\\s*(ba|z)?sh", "Remove-Item.*-Recurse.*-Force|Remove-Item.*-Force.*-Recurse", "format\\s+[a-zA-Z]:", "mkfs", "dd\\s+if="],
  "dangerPaths": ["\\.env($|\\.)", "^/etc/", "^C:\\\\Windows\\\\", "\\.ssh[\\\\/]", "\\.aws[\\\\/]"] }
```
Classification: dangerPatterns match on Bash/PowerShell command; dangerPaths match on file_path of Edit/Write/MultiEdit/NotebookEdit → `danger`. Else tool in autoTools → `auto`; in approveTools or starts with approveMcpPrefix → `approve`; anything else → `auto` (unknown tools are not blocked; Claude Code's own permission check still applies because we respond empty).

serialManager.ts:
- Auto-detect: first port with vendorId `303a` (case-insensitive) and productId `1001`; or `config.port`/`--port` if not "auto".
- Open with baudRate, `dtr`/`rts` from config set explicitly after open (`port.set({dtr, rts})`) and `hupcl: false` where supported, so opening never resets the board.
- Read lines (LF); ignore lines not starting with `{`; parse JSON; ignore parse errors. `log` messages are printed to console. `ready` → mark connected, resend current state and the pending approval head (if any).
- Write: one JSON + "\n" per message; if not connected, drop (don't queue state messages).
- Reconnect: on close/error, mark disconnected, resolve every pending approval with "ask" (and clear the queue), retry detection every 2 s forever.
- `tick` every 2 s while connected: `{"type":"tick","ts":<unix s>,"tz":<local offset seconds, e.g. 32400>,"project":"<name>","muted":<bool>}`.
- Treat the watch as connected only after the port opened (and from then on); `ready` is optional.
- Watch → `action` `toggle_mute` toggles muted (log it); muted is also reported in tick.

Mock mode (`--mock`): no serial port. Every message that would go to the watch is printed as `→ watch: <json>`. Lines typed on stdin are treated as lines from the watch; shorthands: `a` = approval_res allow for the current head, `d` = deny, `m` = action toggle_mute; anything starting with `{` is passed through raw. In mock mode the watch counts as connected.

Logging: concise one-line console logs for each hook event and decision. Never log full file contents.

## Tests (bridge/test/*.test.ts → compiled)
- policy: auto/approve/danger cases incl. `rm -rf /`, `git push -f origin main`, `.env` write, mcp tool, unknown tool.
- truncation: detail with Japanese text over 1024 bytes stays ≤ 1024 bytes as a full NDJSON line and is valid UTF-8.
- approvalQueue: FIFO order, timeout → ask (use a short timeout in the test), disconnect → all ask.
- relay.mjs: with nothing listening on 17321... use an env var `CLAUDE_WATCH_PORT` (default 17321) in relay.mjs so tests can point it at an unused port; assert exit code 0, empty stdout, finishes < 1 s.

## Done when
`cd bridge && npm install && npm run build && npm test` all pass. Write a short `bridge/README.md` (Japanese) on how to start (`npm start`, `npm run mock`). Report what you built and the test output at the end.
