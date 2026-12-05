import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { SerialManager } from "#src/serialManager.js";

describe("SerialManager protocol & mock handling", () => {
  it("ignores non-JSON lines and malformed JSON, handles ready/approval_res/toggle_mute", () => {
    let readyCount = 0;
    const responses: Array<{ id: string; decision: string }> = [];
    const mutes: boolean[] = [];

    const sm = new SerialManager(
      {
        port: "auto",
        baudRate: 115200,
        dtr: false,
        rts: false,
        mock: true,
      },
      {
        getProject: () => "demo",
        getHeadApprovalId: () => "req_1",
        onReady: () => {
          readyCount++;
        },
        onApprovalRes: (id, decision) => {
          responses.push({ id, decision });
        },
        onDisconnect: () => {},
        onMuteChanged: (muted) => {
          mutes.push(muted);
        },
      }
    );

    // Boot ROM logs / garbage lines must be ignored silently
    sm.handleIncomingLine("ESP-ROM:esp32s3-20210327");
    sm.handleIncomingLine("Build:Mar 27 2021");
    sm.handleIncomingLine("");
    sm.handleIncomingLine("{not valid json");
    assert.equal(readyCount, 0);
    assert.equal(responses.length, 0);

    // Ready message
    sm.handleIncomingLine('{"type":"ready","fw":"0.1.0","device":"m5-stopwatch"}\r');
    assert.equal(readyCount, 1);
    assert.equal(sm.isConnected(), true);

    // Mock shorthands: a, d, m, and raw JSON
    sm.handleMockInput("a");
    sm.handleMockInput("d");
    sm.handleMockInput('{"type":"approval_res","id":"req_9","decision":"allow"}');
    assert.deepEqual(responses, [
      { id: "req_1", decision: "allow" },
      { id: "req_1", decision: "deny" },
      { id: "req_9", decision: "allow" },
    ]);

    assert.equal(sm.isMuted(), false);
    sm.handleMockInput("m");
    assert.equal(sm.isMuted(), true);
    sm.handleMockInput("m");
    assert.equal(sm.isMuted(), false);
    assert.deepEqual(mutes, [true, false]);

    sm.stop();
  });
});
