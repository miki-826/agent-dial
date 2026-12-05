#!/usr/bin/env node
// Registers (or removes) the agent-dial hooks in Claude Code's user settings.
//
//   node hooks/install.mjs               install / update the hooks
//   node hooks/install.mjs --autostart   also start the bridge at Windows login
//   node hooks/install.mjs --uninstall   remove the hooks (and the autostart entry)
//   --settings <file>                    use another settings.json
//
// Paths are taken from where this repository lives and written with forward
// slashes, so nothing has to be edited by hand. The previous settings file is
// kept as settings.json.bak-agent-dial.
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const EVENTS = {
  UserPromptSubmit: 5,
  PreToolUse: 5,
  PermissionRequest: 60, // waits for the watch (30 s by default)
  PostToolUse: 5,
  Stop: 5,
  Notification: 5,
  SessionEnd: 5,
};

const posix = (p) => p.replace(/\\/g, "/");
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const relay = posix(path.join(repo, "hooks", "relay.mjs"));
const node = posix(process.execPath);

const argv = process.argv.slice(2);
const uninstall = argv.includes("--uninstall");
const autostart = argv.includes("--autostart");
const si = argv.indexOf("--settings");
const settingsPath = si >= 0 ? path.resolve(argv[si + 1]) : path.join(os.homedir(), ".claude", "settings.json");

const isOurs = (h) =>
  [h?.command, ...(Array.isArray(h?.args) ? h.args : [])].some((v) => String(v ?? "").includes("relay.mjs"));

let settings = {};
if (fs.existsSync(settingsPath)) {
  const raw = fs.readFileSync(settingsPath, "utf8");
  try {
    settings = JSON.parse(raw);
  } catch {
    console.error(`${settingsPath} is not valid JSON; fix it first. Nothing was changed.`);
    process.exit(1);
  }
  fs.writeFileSync(settingsPath + ".bak-agent-dial", raw);
} else {
  fs.mkdirSync(path.dirname(settingsPath), { recursive: true });
}

// Drop our previous entries (whatever path they used), keep everything else.
const hooks = settings.hooks && typeof settings.hooks === "object" ? settings.hooks : {};
for (const ev of Object.keys(hooks)) {
  if (!Array.isArray(hooks[ev])) continue;
  hooks[ev] = hooks[ev]
    .map((g) => ({ ...g, hooks: (g.hooks ?? []).filter((h) => !isOurs(h)) }))
    .filter((g) => g.hooks.length > 0);
  if (hooks[ev].length === 0) delete hooks[ev];
}
if (!uninstall) {
  for (const [ev, timeout] of Object.entries(EVENTS)) {
    (hooks[ev] ??= []).push({ hooks: [{ type: "command", command: node, args: [relay, ev], timeout }] });
  }
}
settings.hooks = hooks;
if (Object.keys(hooks).length === 0) delete settings.hooks;
fs.writeFileSync(settingsPath, JSON.stringify(settings, null, 2) + "\n");

// Read it back so a broken path is caught here, not by silence later.
const check = JSON.parse(fs.readFileSync(settingsPath, "utf8"));
const ours = Object.entries(check.hooks ?? {}).flatMap(([ev, gs]) =>
  gs.flatMap((g) => g.hooks.filter(isOurs).map((h) => [ev, h]))
);
if (!uninstall) {
  for (const [, h] of ours) {
    if (h.command !== node || h.args?.[0] !== relay || !fs.existsSync(h.command) || !fs.existsSync(h.args[0])) {
      console.error("Verification failed: a stored hook path does not exist.", h);
      process.exit(1);
    }
  }
}
console.log(`${uninstall ? "Removed" : "Installed"} agent-dial hooks in ${settingsPath}` +
  (uninstall ? "" : ` (${ours.length} events)`));

// Windows autostart: a tiny .vbs in the Startup folder that runs the bridge hidden.
if (process.platform === "win32" && process.env.APPDATA) {
  const startup = path.join(process.env.APPDATA, "Microsoft", "Windows", "Start Menu", "Programs", "Startup");
  const link = path.join(startup, "agent-dial-bridge.vbs");
  if (uninstall) {
    if (fs.existsSync(link)) {
      fs.rmSync(link);
      console.log(`Removed autostart: ${link}`);
    }
  } else if (autostart) {
    const target = path.join(repo, "bridge", "start-hidden.vbs");
    fs.writeFileSync(link, `CreateObject("WScript.Shell").Run "wscript.exe ""${target}""", 0, False\r\n`);
    console.log(`Autostart: ${link}`);
  }
}
console.log("Restart Claude Code (open a new session) for the hooks to take effect.");
