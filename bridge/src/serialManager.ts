import readline from "node:readline";
import { SerialPort } from "serialport";
import {
  PcToWatchMessage,
  serializeNdjsonLine,
  TickMessage,
  WatchToPcMessage,
} from "./protocol.js";
import { WatchSettings, WatchSettingsStore } from "./watchSettings.js";

const WATCH_VENDOR_ID = "303a";
const WATCH_PRODUCT_ID = "1001";
const TICK_INTERVAL_MS = 2000;
const RECONNECT_INTERVAL_MS = 2000;

export interface SerialManagerConfig {
  port: string;
  baudRate: number;
  dtr: boolean;
  rts: boolean;
  mock: boolean;
  /** Persisted menu settings; an in-memory store is used if omitted. */
  settings?: WatchSettingsStore;
}

export interface SerialManagerCallbacks {
  getProject: () => string;
  getHeadApprovalId: () => string | null;
  onReady: () => void;
  onApprovalRes: (id: string, decision: string) => void;
  onDisconnect: () => void;
  onMuteChanged?: (muted: boolean) => void;
  onSettingsChanged?: (settings: WatchSettings) => void;
}

function normalizeHexId(id?: string): string {
  if (!id) return "";
  return id.toLowerCase().replace(/^0x/, "").padStart(4, "0");
}

function getLocalTzOffsetSeconds(): number {
  const offset = -new Date().getTimezoneOffset() * 60;
  return offset === 0 ? 0 : offset;
}

export class SerialManager {
  private readonly config: SerialManagerConfig;
  private readonly callbacks: SerialManagerCallbacks;

  private port: SerialPort | null = null;
  private connected = false;
  private currentPortPath: string | null = null;
  private readonly settings: WatchSettingsStore;
  private stopped = false;

  private lineBuffer = "";
  private tickTimer: ReturnType<typeof setInterval> | null = null;
  private reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private connecting = false;
  private rl: readline.Interface | null = null;

  constructor(config: SerialManagerConfig, callbacks: SerialManagerCallbacks) {
    this.config = config;
    this.callbacks = callbacks;
    this.settings = config.settings ?? new WatchSettingsStore(null);
  }

  isConnected(): boolean {
    return this.connected;
  }

  getPortPath(): string | null {
    return this.currentPortPath;
  }

  isMuted(): boolean {
    return this.settings.get().muted;
  }

  start(): void {
    this.stopped = false;
    if (this.config.mock) {
      this.startMock();
      return;
    }
    void this.tryConnect();
  }

  stop(): void {
    this.stopped = true;
    this.stopTick();
    if (this.reconnectTimer !== null) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
    if (this.rl) {
      this.rl.close();
      this.rl = null;
    }
    if (this.port) {
      const p = this.port;
      this.port = null;
      this.connected = false;
      this.currentPortPath = null;
      if (p.isOpen) {
        p.close(() => {
          // ignore close errors on shutdown
        });
      }
    } else {
      this.connected = false;
      this.currentPortPath = null;
    }
  }

  send(msg: PcToWatchMessage): boolean {
    if (!this.connected) {
      return false;
    }
    const line = serializeNdjsonLine(msg);
    if (this.config.mock) {
      console.log(`→ watch: ${line.trimEnd()}`);
      return true;
    }
    if (!this.port || !this.port.isOpen) {
      return false;
    }
    try {
      this.port.write(line, "utf8", (err) => {
        if (err) {
          console.error(`[serial] write error: ${err.message}`);
        }
      });
      return true;
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err);
      console.error(`[serial] write exception: ${message}`);
      return false;
    }
  }

  /**
   * Handle a single raw line from the watch (or mock stdin raw JSON).
   */
  handleIncomingLine(rawLine: string): void {
    const line = rawLine.replace(/\r$/, "");
    if (!line.startsWith("{")) {
      return;
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(line);
    } catch {
      return;
    }
    if (!parsed || typeof parsed !== "object") {
      return;
    }
    const msg = parsed as Partial<WatchToPcMessage>;
    switch (msg.type) {
      case "log": {
        if (typeof msg.msg === "string") {
          console.log(`[watch] ${msg.msg}`);
        }
        break;
      }
      case "ready": {
        const fw = typeof msg.fw === "string" ? msg.fw : "?";
        const dev = typeof msg.device === "string" ? msg.device : "?";
        console.log(`[watch] ready (device=${dev}, fw=${fw})`);
        this.connected = true;
        this.callbacks.onReady();
        break;
      }
      case "approval_res": {
        if (typeof msg.id === "string" && typeof msg.decision === "string") {
          this.callbacks.onApprovalRes(msg.id, msg.decision);
        }
        break;
      }
      case "action": {
        if (msg.cmd === "toggle_mute") {
          const muted = !this.settings.get().muted;
          this.settings.set("muted", muted);
          console.log(`[watch] action toggle_mute → muted=${muted}`);
          this.callbacks.onMuteChanged?.(muted);
          this.callbacks.onSettingsChanged?.(this.settings.get());
          this.sendTick();
        } else if (msg.cmd === "set" && typeof msg.key === "string") {
          const before = this.settings.get();
          if (this.settings.set(msg.key, msg.value)) {
            const after = this.settings.get();
            console.log(`[watch] action set ${msg.key}=${JSON.stringify(msg.value)}`);
            if (before.muted !== after.muted) this.callbacks.onMuteChanged?.(after.muted);
            this.callbacks.onSettingsChanged?.(after);
          } else {
            console.warn(`[watch] action set rejected: ${msg.key}=${JSON.stringify(msg.value)}`);
          }
          this.sendTick();   // echo the stored values either way
        }
        break;
      }
      default:
        break;
    }
  }

  private startMock(): void {
    this.connected = true;
    this.currentPortPath = "mock";
    console.log(
      "[serial] mock mode enabled (stdin: a=allow, d=deny, m=toggle_mute, {...}=raw JSON)"
    );
    this.startTick();

    this.rl = readline.createInterface({
      input: process.stdin,
      terminal: false,
    });
    this.rl.on("line", (input) => {
      this.handleMockInput(input);
    });
  }

  handleMockInput(input: string): void {
    const trimmed = input.trim();
    if (!trimmed) return;

    if (trimmed === "a" || trimmed === "d") {
      const headId = this.callbacks.getHeadApprovalId();
      if (!headId) {
        console.log("[mock] no pending approval");
        return;
      }
      const decision = trimmed === "a" ? "allow" : "deny";
      this.handleIncomingLine(
        JSON.stringify({ type: "approval_res", id: headId, decision })
      );
      return;
    }

    if (trimmed === "m") {
      this.handleIncomingLine(
        JSON.stringify({ type: "action", cmd: "toggle_mute" })
      );
      return;
    }

    if (trimmed.startsWith("{")) {
      this.handleIncomingLine(trimmed);
      return;
    }

    console.log(
      "[mock] unknown input (use: a=allow, d=deny, m=toggle_mute, or JSON starting with '{')"
    );
  }

  private async resolvePortPath(): Promise<string | null> {
    if (this.config.port && this.config.port.toLowerCase() !== "auto") {
      return this.config.port;
    }
    try {
      const ports = await SerialPort.list();
      const match = ports.find(
        (p) =>
          normalizeHexId(p.vendorId) === WATCH_VENDOR_ID &&
          normalizeHexId(p.productId) === WATCH_PRODUCT_ID
      );
      return match ? match.path : null;
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err);
      console.error(`[serial] port scan error: ${message}`);
      return null;
    }
  }

  private async tryConnect(): Promise<void> {
    if (this.stopped || this.connecting || this.connected) {
      return;
    }
    this.connecting = true;

    try {
      const targetPath = await this.resolvePortPath();
      if (this.stopped) return;

      if (!targetPath) {
        this.scheduleReconnect();
        return;
      }

      console.log(
        `[serial] opening ${targetPath} (${this.config.baudRate}bps, dtr=${this.config.dtr}, rts=${this.config.rts})`
      );

      const port = new SerialPort({
        path: targetPath,
        baudRate: this.config.baudRate,
        autoOpen: false,
        hupcl: false,
      });
      this.port = port;
      this.lineBuffer = "";

      let disconnected = false;
      const handleLost = (reason: string) => {
        if (disconnected) return;
        disconnected = true;

        const wasConnected = this.connected;
        if (this.port === port) {
          this.port = null;
        }
        this.connected = false;
        this.currentPortPath = null;
        this.stopTick();

        if (wasConnected) {
          console.log(`[serial] disconnected (${reason})`);
          this.callbacks.onDisconnect();
        } else {
          console.error(`[serial] connection failed (${reason})`);
        }

        if (port.isOpen) {
          port.close(() => {
            // ignore
          });
        }
        this.scheduleReconnect();
      };

      port.on("data", (chunk: Buffer) => {
        this.lineBuffer += chunk.toString("utf8");
        let idx = this.lineBuffer.indexOf("\n");
        while (idx !== -1) {
          const line = this.lineBuffer.slice(0, idx);
          this.lineBuffer = this.lineBuffer.slice(idx + 1);
          this.handleIncomingLine(line);
          idx = this.lineBuffer.indexOf("\n");
        }
        // Prevent unbounded memory growth if garbage without newlines arrives
        if (this.lineBuffer.length > 8192) {
          this.lineBuffer = "";
        }
      });

      port.on("close", () => handleLost("port closed"));
      port.on("error", (err: Error) => handleLost(err.message));

      port.open((openErr) => {
        if (openErr) {
          handleLost(openErr.message);
          return;
        }
        if (this.stopped) {
          port.close(() => {});
          return;
        }

        port.set({ dtr: this.config.dtr, rts: this.config.rts }, (setErr) => {
          if (setErr) {
            console.warn(
              `[serial] warning: port.set(dtr=${this.config.dtr}, rts=${this.config.rts}) failed: ${setErr.message}`
            );
          }
          if (this.stopped || disconnected) return;

          this.connected = true;
          this.currentPortPath = targetPath;
          console.log(`[serial] connected to ${targetPath}`);
          this.sendTick();
          this.startTick();
        });
      });
    } finally {
      this.connecting = false;
    }
  }

  private scheduleReconnect(): void {
    if (this.stopped || this.reconnectTimer !== null) return;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      void this.tryConnect();
    }, RECONNECT_INTERVAL_MS);
  }

  private sendTick(): void {
    if (!this.connected) return;
    const s = this.settings.get();
    const tick: TickMessage = {
      type: "tick",
      ts: Math.floor(Date.now() / 1000),
      tz: getLocalTzOffsetSeconds(),
      project: this.callbacks.getProject(),
      muted: s.muted,
      cfg: { bright: s.bright, vib: s.vib, snd: s.snd, dim: s.dim, timeout: s.timeout },
    };
    this.send(tick);
  }

  private startTick(): void {
    this.stopTick();
    this.tickTimer = setInterval(() => {
      this.sendTick();
    }, TICK_INTERVAL_MS);
  }

  private stopTick(): void {
    if (this.tickTimer !== null) {
      clearInterval(this.tickTimer);
      this.tickTimer = null;
    }
  }
}
