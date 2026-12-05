import fs from "node:fs";

/**
 * Settings changed from the watch's menu. They live on the PC (the firmware
 * never writes flash), are sent back in every tick, and survive restarts.
 */
export interface WatchSettings {
  /** Screen brightness level 1-4. */
  bright: number;
  /** Vibration on/off. */
  vib: boolean;
  /** Approval chime: 0 off, 1 low, 2 medium, 3 high. */
  snd: number;
  /** Minutes of quiet before the screen dims; 0 = never. */
  dim: number;
  /** "PC only": approvals stay on the PC. */
  muted: boolean;
  /** Seconds the watch waits for an approval before handing back to the PC. */
  timeout: number;
}

export const TIMEOUT_CHOICES = [15, 30, 60] as const;
export const DIM_CHOICES = [0, 5, 15, 30] as const;

export class WatchSettingsStore {
  private value: WatchSettings;

  constructor(
    private readonly file: string | null,
    defaults: Partial<WatchSettings> = {}
  ) {
    this.value = { bright: 3, vib: true, snd: 3, dim: 5, muted: false, timeout: 30, ...defaults };
    if (file && fs.existsSync(file)) {
      try {
        const saved = JSON.parse(fs.readFileSync(file, "utf8")) as Record<string, unknown>;
        for (const [k, v] of Object.entries(saved)) this.apply(k, v);
      } catch {
        console.warn(`[settings] ignoring unreadable ${file}`);
      }
    }
  }

  get(): WatchSettings {
    return { ...this.value };
  }

  /** Validates and stores one setting; returns false if key/value is not accepted. */
  set(key: string, raw: unknown): boolean {
    if (!this.apply(key, raw)) return false;
    if (this.file) {
      try {
        fs.writeFileSync(this.file, JSON.stringify(this.value, null, 2) + "\n");
      } catch (err) {
        console.warn(`[settings] could not save: ${err instanceof Error ? err.message : String(err)}`);
      }
    }
    return true;
  }

  private apply(key: string, raw: unknown): boolean {
    const num = typeof raw === "boolean" ? (raw ? 1 : 0) : Number(raw);
    switch (key) {
      case "bright":
        if (!Number.isInteger(num) || num < 1 || num > 4) return false;
        this.value.bright = num;
        return true;
      case "snd": {
        const v = raw === true ? 3 : num;
        if (!Number.isInteger(v) || v < 0 || v > 3) return false;
        this.value.snd = v;
        return true;
      }
      case "vib":
      case "muted":
        if (num !== 0 && num !== 1) return false;
        this.value[key] = num === 1;
        return true;
      case "dim":
        if (!(DIM_CHOICES as readonly number[]).includes(num)) return false;
        this.value.dim = num;
        return true;
      case "timeout":
        if (!(TIMEOUT_CHOICES as readonly number[]).includes(num)) return false;
        this.value.timeout = num;
        return true;
      default:
        return false;
    }
  }
}
