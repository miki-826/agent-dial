import path from "node:path";

export const MAX_NDJSON_BYTES = 1024;

export type WatchStateName = "IDLE" | "THINKING" | "WORKING" | "DONE" | "ALERT";

export interface TickMessage {
  type: "tick";
  ts: number;
  tz: number;
  project: string;
  muted: boolean;
  /** Menu settings echoed back to the watch (see watchSettings.ts). */
  cfg?: { bright: number; vib: boolean; snd: number; dim: number; timeout: number };
}

export interface StateMessage {
  type: "state";
  state: WatchStateName;
  tool?: string;
  detail?: string;
  /** 0-100: how far through Claude's TODO list (WORKING/THINKING only). */
  progress?: number;
}

export interface ApprovalReqMessage {
  type: "approval_req";
  id: string;
  tool: string;
  detail: string;
  danger: boolean;
  timeout: number;
}

export interface ApprovalCancelMessage {
  type: "approval_cancel";
  id: string;
  reason: string;
}

export type PcToWatchMessage =
  | TickMessage
  | StateMessage
  | ApprovalReqMessage
  | ApprovalCancelMessage;

export interface ReadyMessage {
  type: "ready";
  fw?: string;
  device?: string;
}

export interface ApprovalResMessage {
  type: "approval_res";
  id: string;
  decision: "allow" | "deny";
}

export interface ActionMessage {
  type: "action";
  cmd: string;
  /** cmd "set": which setting and its new value */
  key?: string;
  value?: unknown;
}

export interface LogMessage {
  type: "log";
  msg: string;
}

export type WatchToPcMessage =
  | ReadyMessage
  | ApprovalResMessage
  | ActionMessage
  | LogMessage;

export type PermissionDecision = "allow" | "deny" | "ask";

export interface PreToolUseHookOutput {
  hookSpecificOutput: {
    hookEventName: "PreToolUse";
    permissionDecision: PermissionDecision;
    permissionDecisionReason: string;
  };
}

/* PermissionRequest fires only when Claude Code is about to show its own
 * permission dialog, so auto-allowed tools never reach the watch. Returning
 * nothing leaves that dialog in place. */
export interface PermissionRequestHookOutput {
  hookSpecificOutput: {
    hookEventName: "PermissionRequest";
    decision: { behavior: "allow" } | { behavior: "deny"; message: string };
  };
}

export function makePermissionRequestResponse(
  decision: "allow" | "deny",
  reason: string
): PermissionRequestHookOutput {
  return {
    hookSpecificOutput: {
      hookEventName: "PermissionRequest",
      decision:
        decision === "allow"
          ? { behavior: "allow" }
          : { behavior: "deny", message: reason },
    },
  };
}

export interface HookPayload {
  session_id?: string;
  cwd?: string;
  hook_event_name?: string;
  tool_name?: string;
  tool_input?: Record<string, unknown>;
  message?: string;
  prompt?: string;
  [key: string]: unknown;
}

export function makePreToolUseResponse(
  decision: PermissionDecision,
  reason: string
): PreToolUseHookOutput {
  return {
    hookSpecificOutput: {
      hookEventName: "PreToolUse",
      permissionDecision: decision,
      permissionDecisionReason: reason,
    },
  };
}

export function collapseWhitespace(text: string): string {
  return text.replace(/\s+/g, " ").trim();
}

export function extractProjectName(cwd?: string): string {
  if (!cwd || typeof cwd !== "string") return "";
  const trimmed = cwd.trim();
  if (!trimmed) return "";
  const withoutTrailing = trimmed.replace(/[\\/]+$/, "");
  if (!withoutTrailing) return path.basename(trimmed);
  const parts = withoutTrailing.split(/[\\/]/);
  return parts[parts.length - 1] ?? "";
}

function makeRelativeIfInside(filePath: string, cwd?: string): string {
  if (!cwd) return filePath;
  const isAbs =
    path.isAbsolute(filePath) ||
    /^[a-zA-Z]:[\\/]/.test(filePath) ||
    filePath.startsWith("/");
  if (!isAbs) return filePath;

  // Use POSIX or Win32 relative depending on path style to be deterministic
  const usePosix =
    cwd.startsWith("/") &&
    filePath.startsWith("/") &&
    !cwd.includes("\\") &&
    !filePath.includes("\\");
  const rel = usePosix
    ? path.posix.relative(cwd, filePath)
    : path.win32.relative(cwd, filePath);

  if (rel === "") return ".";
  if (
    rel === ".." ||
    rel.startsWith("..\\") ||
    rel.startsWith("../") ||
    path.win32.isAbsolute(rel) ||
    path.posix.isAbsolute(rel)
  ) {
    return filePath;
  }
  return rel.replace(/\\/g, "/");
}

const FILE_PATH_TOOLS = new Set([
  "Edit",
  "Write",
  "MultiEdit",
  "Read",
  "NotebookEdit",
]);

export function formatToolDetail(
  toolName: string,
  toolInput?: Record<string, unknown>,
  cwd?: string
): string {
  if (!toolInput || typeof toolInput !== "object") {
    return "";
  }

  let raw = "";
  if (toolName === "Bash" || toolName === "PowerShell") {
    if (typeof toolInput.command === "string") {
      raw = toolInput.command;
    }
  } else if (FILE_PATH_TOOLS.has(toolName)) {
    const fp =
      typeof toolInput.file_path === "string"
        ? toolInput.file_path
        : typeof toolInput.notebook_path === "string"
          ? toolInput.notebook_path
          : "";
    if (fp) {
      raw = makeRelativeIfInside(fp, cwd);
    }
  } else if (toolName === "Glob" || toolName === "Grep") {
    if (typeof toolInput.pattern === "string") {
      raw = toolInput.pattern;
    }
  } else if (toolName === "WebFetch") {
    if (typeof toolInput.url === "string") {
      raw = toolInput.url;
    }
  }

  if (!raw) {
    try {
      raw = JSON.stringify(toolInput);
    } catch {
      raw = "";
    }
  }

  return collapseWhitespace(raw);
}

const ELLIPSIS = "…";
const ELLIPSIS_BYTES = Buffer.byteLength(ELLIPSIS, "utf8"); // 3 bytes

/**
 * Truncate a string so that its JSON-escaped UTF-8 representation plus trailing "…"
 * fits within `maxJsonContentBytes` UTF-8 bytes without splitting any Unicode code point.
 */
function truncateForJsonBudget(
  value: string,
  maxJsonContentBytes: number
): string {
  if (maxJsonContentBytes <= 0) return "";
  if (maxJsonContentBytes < ELLIPSIS_BYTES) return "";

  const budget = maxJsonContentBytes - ELLIPSIS_BYTES;
  let used = 0;
  let out = "";

  for (const cp of value) {
    const escaped = JSON.stringify(cp).slice(1, -1);
    const cpBytes = Buffer.byteLength(escaped, "utf8");
    if (used + cpBytes > budget) {
      break;
    }
    out += cp;
    used += cpBytes;
  }

  return out + ELLIPSIS;
}

/**
 * Serialize a PC→Watch message as a single NDJSON line (trailing "\n")
 * strictly <= maxBytes UTF-8 bytes (default 1024).
 * Truncates `detail` (or `project` if needed) on valid UTF-8 code-point boundaries with "…".
 */
export function serializeNdjsonLine(
  msg: PcToWatchMessage,
  maxBytes: number = MAX_NDJSON_BYTES
): string {
  const initial = JSON.stringify(msg) + "\n";
  if (Buffer.byteLength(initial, "utf8") <= maxBytes) {
    return initial;
  }

  const copy: Record<string, unknown> = { ...msg };

  if (typeof copy.detail === "string") {
    const emptyLine = JSON.stringify({ ...copy, detail: "" }) + "\n";
    const overhead = Buffer.byteLength(emptyLine, "utf8");
    const budget = maxBytes - overhead;
    copy.detail = truncateForJsonBudget(copy.detail, budget);
    const candidate = JSON.stringify(copy) + "\n";
    if (Buffer.byteLength(candidate, "utf8") <= maxBytes) {
      return candidate;
    }
  }

  if (typeof copy.project === "string") {
    const emptyLine = JSON.stringify({ ...copy, project: "" }) + "\n";
    const overhead = Buffer.byteLength(emptyLine, "utf8");
    const budget = maxBytes - overhead;
    copy.project = truncateForJsonBudget(copy.project, budget);
    const candidate = JSON.stringify(copy) + "\n";
    if (Buffer.byteLength(candidate, "utf8") <= maxBytes) {
      return candidate;
    }
  }

  return JSON.stringify(copy) + "\n";
}

export function truncateForLog(text: string, maxChars = 120): string {
  const collapsed = collapseWhitespace(text);
  const cps = Array.from(collapsed);
  if (cps.length <= maxChars) return collapsed;
  return cps.slice(0, maxChars - 1).join("") + ELLIPSIS;
}
