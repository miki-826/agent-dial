import { describe, it } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { WatchSettingsStore } from "#src/watchSettings.js";

describe("WatchSettingsStore", () => {
  it("validates, persists and reloads", () => {
    const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), "cw-")), "s.json");
    const a = new WatchSettingsStore(file, { timeout: 30 });
    assert.equal(a.set("bright", 4), true);
    assert.equal(a.set("bright", 9), false);
    assert.equal(a.set("vib", 0), true);
    assert.equal(a.set("timeout", 60), true);
    assert.equal(a.set("timeout", 45), false);
    assert.equal(a.set("dim", 0), true);
    assert.equal(a.set("dim", 7), false);
    assert.equal(a.set("nope", 1), false);
    const b = new WatchSettingsStore(file, { timeout: 30 });
    assert.deepEqual(b.get(), { bright: 4, vib: false, snd: 3, dim: 0, muted: false, timeout: 60 });
  });
});
