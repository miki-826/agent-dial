import fs from "node:fs";

export type DangerMode = "A" | "B";
export type ToolClassification = "auto" | "approve" | "danger";

export interface BridgeConfig {
  port: string;
  baudRate: number;
  dtr: boolean;
  rts: boolean;
  dangerMode: DangerMode;
  approvalTimeoutSec: number;
  autoTools: string[];
  approveTools: string[];
  approveMcpPrefix: string;
  dangerPatterns: string[];
  dangerPaths: string[];
}

export const DEFAULT_CONFIG: BridgeConfig = {
  port: "auto",
  baudRate: 115200,
  dtr: false,
  rts: false,
  dangerMode: "A",
  approvalTimeoutSec: 30,
  autoTools: [
    "Read",
    "Glob",
    "Grep",
    "LS",
    "TodoRead",
    "TodoWrite",
    "WebSearch",
    "WebFetch",
    "NotebookRead",
    "Task",
    "Agent",
    "ToolSearch",
    "Skill",
  ],
  approveTools: [
    "Bash",
    "PowerShell",
    "Edit",
    "Write",
    "MultiEdit",
    "NotebookEdit",
  ],
  approveMcpPrefix: "mcp__",
  dangerPatterns: [
    "rm\\s+-[a-zA-Z]*r[a-zA-Z]*f|rm\\s+-[a-zA-Z]*f[a-zA-Z]*r",
    "git\\s+push\\b.*(--force|-f\\b)",
    "git\\s+reset\\s+--hard",
    "chmod\\s+(-R\\s+)?777",
    "(curl|wget)[^|]*\\|\\s*(ba|z)?sh",
    "Remove-Item.*-Recurse.*-Force|Remove-Item.*-Force.*-Recurse",
    "format\\s+[a-zA-Z]:",
    "mkfs",
    "dd\\s+if=",
  ],
  dangerPaths: [
    "\\.env($|\\.)",
    "^/etc/",
    "^C:\\\\Windows\\\\",
    "\\.ssh[\\\\/]",
    "\\.aws[\\\\/]",
  ],
};

export function loadConfig(configPath: string): BridgeConfig {
  const raw = fs.readFileSync(configPath, "utf8");
  const parsed = JSON.parse(raw) as Partial<BridgeConfig>;
  return {
    ...DEFAULT_CONFIG,
    ...parsed,
    dangerMode: parsed.dangerMode === "B" ? "B" : "A",
  };
}

const COMMAND_TOOLS = new Set(["Bash", "PowerShell"]);
const WRITE_PATH_TOOLS = new Set([
  "Edit",
  "Write",
  "MultiEdit",
  "NotebookEdit",
]);

export class Policy {
  private readonly autoTools: Set<string>;
  private readonly approveTools: Set<string>;
  private readonly approveMcpPrefix: string;
  private readonly dangerPatternRegexes: RegExp[];
  private readonly dangerPathRegexes: RegExp[];
  readonly dangerMode: DangerMode;

  constructor(config: BridgeConfig) {
    this.autoTools = new Set(config.autoTools);
    this.approveTools = new Set(config.approveTools);
    this.approveMcpPrefix = config.approveMcpPrefix;
    this.dangerMode = config.dangerMode;
    this.dangerPatternRegexes = config.dangerPatterns.map(
      (p) => new RegExp(p, "i")
    );
    this.dangerPathRegexes = config.dangerPaths.map((p) => new RegExp(p, "i"));
  }

  classify(
    toolName: string,
    toolInput?: Record<string, unknown>
  ): ToolClassification {
    if (COMMAND_TOOLS.has(toolName)) {
      const cmd =
        toolInput && typeof toolInput.command === "string"
          ? toolInput.command
          : "";
      if (cmd && this.dangerPatternRegexes.some((re) => re.test(cmd))) {
        return "danger";
      }
    }

    if (WRITE_PATH_TOOLS.has(toolName)) {
      const fp =
        toolInput && typeof toolInput.file_path === "string"
          ? toolInput.file_path
          : toolInput && typeof toolInput.notebook_path === "string"
            ? toolInput.notebook_path
            : "";
      if (fp) {
        const winNormalized = fp.replace(/\//g, "\\");
        const matched = this.dangerPathRegexes.some(
          (re) => re.test(fp) || re.test(winNormalized)
        );
        if (matched) {
          return "danger";
        }
      }
    }

    if (this.autoTools.has(toolName)) {
      return "auto";
    }

    if (
      this.approveTools.has(toolName) ||
      (this.approveMcpPrefix.length > 0 &&
        toolName.startsWith(this.approveMcpPrefix))
    ) {
      return "approve";
    }

    return "auto";
  }
}
