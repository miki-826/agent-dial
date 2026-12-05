import http from "node:http";
import { ApprovalQueue } from "./approvalQueue.js";
import { Policy } from "./policy.js";
import { ProgressTracker } from "./progress.js";
import {
  collapseWhitespace,
  extractProjectName,
  formatToolDetail,
  HookPayload,
  makePermissionRequestResponse,
  makePreToolUseResponse,
  PcToWatchMessage,
  StateMessage,
  truncateForLog,
} from "./protocol.js";

export interface WatchTransport {
  isConnected(): boolean;
  getPortPath(): string | null;
  isMuted(): boolean;
  send(msg: PcToWatchMessage): boolean;
}

export interface BridgeHttpServerOptions {
  host?: string;
  port?: number;
  policy: Policy;
  approvalQueue: ApprovalQueue;
  transport: WatchTransport;
  onProjectChange?: (project: string) => void;
  onStateChange?: (state: StateMessage) => void;
}

function readRequestBody(req: http.IncomingMessage): Promise<string> {
  return new Promise((resolve, reject) => {
    const chunks: Buffer[] = [];
    req.on("data", (chunk: Buffer | string) => {
      chunks.push(typeof chunk === "string" ? Buffer.from(chunk, "utf8") : chunk);
    });
    req.on("end", () => {
      resolve(Buffer.concat(chunks).toString("utf8"));
    });
    req.on("error", reject);
  });
}

export class BridgeHttpServer {
  private readonly host: string;
  private readonly port: number;
  private readonly policy: Policy;
  private readonly approvalQueue: ApprovalQueue;
  private readonly transport: WatchTransport;
  private readonly onProjectChange?: (project: string) => void;
  private readonly onStateChange?: (state: StateMessage) => void;
  private readonly server: http.Server;
  private readonly progress = new ProgressTracker();

  constructor(options: BridgeHttpServerOptions) {
    this.host = options.host ?? "127.0.0.1";
    this.port = options.port ?? 17321;
    this.policy = options.policy;
    this.approvalQueue = options.approvalQueue;
    this.transport = options.transport;
    this.onProjectChange = options.onProjectChange;
    this.onStateChange = options.onStateChange;

    this.server = http.createServer((req, res) => {
      void this.handleRequest(req, res);
    });
  }

  start(): Promise<number> {
    return new Promise((resolve, reject) => {
      const onError = (err: Error) => {
        this.server.off("listening", onListening);
        reject(err);
      };
      const onListening = () => {
        this.server.off("error", onError);
        const addr = this.server.address();
        const actualPort =
          addr && typeof addr === "object" ? addr.port : this.port;
        resolve(actualPort);
      };
      this.server.once("error", onError);
      this.server.once("listening", onListening);
      this.server.listen(this.port, this.host);
    });
  }

  stop(): Promise<void> {
    return new Promise((resolve) => {
      if (!this.server.listening) {
        resolve();
        return;
      }
      this.server.close(() => resolve());
    });
  }

  private emitState(msg: StateMessage): void {
    if (msg.state === "WORKING" || msg.state === "THINKING") {
      const pct = this.progress.percent();
      if (pct !== undefined) msg = { ...msg, progress: pct };
    }
    this.onStateChange?.(msg);
    this.transport.send(msg);
  }

  private async handleRequest(
    req: http.IncomingMessage,
    res: http.ServerResponse
  ): Promise<void> {
    try {
      const urlPath = (req.url ?? "/").split("?")[0];

      if (req.method === "GET" && urlPath === "/status") {
        const status = {
          connected: this.transport.isConnected(),
          port: this.transport.getPortPath(),
          muted: this.transport.isMuted(),
          queue: this.approvalQueue.size,
        };
        const body = JSON.stringify(status);
        res.writeHead(200, {
          "Content-Type": "application/json",
          "Content-Length": Buffer.byteLength(body, "utf8"),
        });
        res.end(body);
        return;
      }

      if (req.method === "POST" && urlPath.startsWith("/hook/")) {
        const eventName = decodeURIComponent(urlPath.slice("/hook/".length));
        const rawBody = await readRequestBody(req);
        let payload: HookPayload = {};
        if (rawBody.trim().length > 0) {
          try {
            const parsed = JSON.parse(rawBody);
            if (parsed && typeof parsed === "object") {
              payload = parsed as HookPayload;
            }
          } catch {
            console.warn(`[hook] ${eventName}: invalid JSON body`);
            res.writeHead(200, { "Content-Type": "application/json" });
            res.end("");
            return;
          }
        }

        await this.handleHookEvent(eventName, payload, res);
        return;
      }

      res.writeHead(404, { "Content-Type": "application/json" });
      res.end(JSON.stringify({ error: "Not found" }));
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err);
      console.error(`[http] error: ${message}`);
      if (!res.headersSent) {
        res.writeHead(200, { "Content-Type": "application/json" });
      }
      if (!res.writableEnded) {
        res.end("");
      }
    }
  }

  private sendEmpty(res: http.ServerResponse): void {
    if (res.writableEnded) return;
    res.writeHead(200, {
      "Content-Type": "application/json",
      "Content-Length": 0,
    });
    res.end("");
  }

  private sendJson(res: http.ServerResponse, data: unknown): void {
    if (res.writableEnded) return;
    const body = JSON.stringify(data);
    res.writeHead(200, {
      "Content-Type": "application/json",
      "Content-Length": Buffer.byteLength(body, "utf8"),
    });
    res.end(body);
  }

  private async handleHookEvent(
    eventName: string,
    payload: HookPayload,
    res: http.ServerResponse
  ): Promise<void> {
    const project = extractProjectName(payload.cwd);
    if (project) {
      this.onProjectChange?.(project);
    }

    switch (eventName) {
      case "UserPromptSubmit": {
        console.log(`[hook] UserPromptSubmit (project=${project || "-"})`);
        this.emitState({ type: "state", state: "THINKING" });
        this.sendEmpty(res);
        return;
      }

      case "PreToolUse": {
        await this.handlePreToolUse(payload, res);
        return;
      }

      case "PermissionRequest": {
        await this.handlePermissionRequest(payload, res);
        return;
      }

      case "PostToolUse": {
        const tool = String(payload.tool_name ?? "");
        this.progress.observe(tool, payload.tool_input, payload.tool_response);
        const detail = formatToolDetail(tool, payload.tool_input, payload.cwd);
        console.log(
          `[hook] PostToolUse tool=${tool} detail="${truncateForLog(detail)}"`
        );
        this.emitState({
          type: "state",
          state: "WORKING",
          tool,
          detail,
        });
        this.sendEmpty(res);
        return;
      }

      case "Stop": {
        console.log(`[hook] Stop (project=${project || "-"})`);
        this.emitState({
          type: "state",
          state: "DONE",
          detail: "Task finished",
        });
        this.progress.reset();
        this.sendEmpty(res);
        return;
      }

      case "SessionEnd": {
        console.log(`[hook] SessionEnd (project=${project || "-"})`);
        this.progress.reset();
        this.emitState({ type: "state", state: "IDLE" });
        this.sendEmpty(res);
        return;
      }

      case "Notification": {
        const detail = collapseWhitespace(String(payload.message ?? ""));
        const kind = String(payload.notification_type ?? "");
        // "Claude is waiting for your input": the turn is over (also after an
        // Esc interrupt, which sends no Stop), so rest instead of alerting.
        if (kind === "idle_prompt" || /waiting for your input/i.test(detail)) {
          console.log(`[hook] Notification idle → IDLE`);
          this.progress.reset();
          this.emitState({ type: "state", state: "IDLE" });
          this.sendEmpty(res);
          return;
        }
        // The watch is already showing this permission request.
        if (kind === "permission_prompt" && this.approvalQueue.size > 0) {
          this.sendEmpty(res);
          return;
        }
        console.log(`[hook] Notification detail="${truncateForLog(detail)}"`);
        this.emitState({
          type: "state",
          state: "ALERT",
          detail,
        });
        this.sendEmpty(res);
        return;
      }

      default: {
        console.log(`[hook] ${eventName} (ignored)`);
        this.sendEmpty(res);
        return;
      }
    }
  }

  private async handlePreToolUse(
    payload: HookPayload,
    res: http.ServerResponse
  ): Promise<void> {
    const tool = String(payload.tool_name ?? "");
    const detail = formatToolDetail(tool, payload.tool_input, payload.cwd);
    const kind = this.policy.classify(tool, payload.tool_input);
    const shortDetail = truncateForLog(detail);

    if (kind === "auto") {
      console.log(
        `[hook] PreToolUse tool=${tool} class=auto → pass detail="${shortDetail}"`
      );
      this.emitState({
        type: "state",
        state: "WORKING",
        tool,
        detail,
      });
      this.sendEmpty(res);
      return;
    }

    if (kind === "danger" && this.policy.dangerMode === "A") {
      console.log(
        `[hook] PreToolUse tool=${tool} class=danger(mode=A) → ask detail="${shortDetail}"`
      );
      this.transport.send({
        type: "state",
        state: "WORKING",
        tool,
        detail: `⚠ ${detail}`,
      });
      this.emitState({
        type: "state",
        state: "ALERT",
        detail: `Dangerous: ${detail} (decide on PC)`,
      });
      this.sendJson(
        res,
        makePreToolUseResponse("ask", "Dangerous operation - confirm on PC")
      );
      return;
    }

    // approve, or danger with dangerMode "B": leave the decision to Claude
    // Code's own permission rules. If it would show a dialog, the
    // PermissionRequest hook routes that dialog to the watch.
    console.log(
      `[hook] PreToolUse tool=${tool} class=${kind} → pass detail="${shortDetail}"`
    );
    this.emitState({ type: "state", state: "WORKING", tool, detail });
    this.sendEmpty(res);
  }

  private async handlePermissionRequest(
    payload: HookPayload,
    res: http.ServerResponse
  ): Promise<void> {
    const tool = String(payload.tool_name ?? "");
    const detail = formatToolDetail(tool, payload.tool_input, payload.cwd);
    const kind = this.policy.classify(tool, payload.tool_input);
    const shortDetail = truncateForLog(detail);
    const tag = `[hook] PermissionRequest tool=${tool} class=${kind}`;

    // Empty output = Claude Code shows its normal dialog on the PC.
    if (kind === "danger" && this.policy.dangerMode === "A") {
      console.log(`${tag} → PC dialog (danger) detail="${shortDetail}"`);
      this.sendEmpty(res);
      return;
    }
    if (this.transport.isMuted()) {
      console.log(`${tag} → PC dialog (muted) detail="${shortDetail}"`);
      this.sendEmpty(res);
      return;
    }
    if (!this.transport.isConnected()) {
      console.log(`${tag} → PC dialog (disconnected) detail="${shortDetail}"`);
      this.sendEmpty(res);
      return;
    }

    const { id, promise } = this.approvalQueue.enqueue({
      tool,
      detail,
      danger: kind === "danger",
    });
    console.log(`${tag} → queued(${id}) detail="${shortDetail}"`);

    const onClose = () => {
      if (!res.writableEnded) {
        this.approvalQueue.cancelById(id, "aborted");
      }
    };
    res.once("close", onClose);

    const outcome = await promise;
    res.off("close", onClose);

    console.log(
      `[hook] PermissionRequest tool=${tool} id=${id} → ${outcome.decision} (${outcome.reason})`
    );
    if (outcome.decision === "ask") {
      this.sendEmpty(res); // timed out / cancelled: PC dialog
      return;
    }
    this.sendJson(
      res,
      makePermissionRequestResponse(outcome.decision, outcome.reason)
    );
  }
}
