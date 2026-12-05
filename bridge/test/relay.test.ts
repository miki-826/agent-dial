import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import net from "node:net";
import path from "node:path";
import { ApprovalQueue } from "#src/approvalQueue.js";
import { BridgeHttpServer, WatchTransport } from "#src/httpServer.js";
import { DEFAULT_CONFIG, Policy } from "#src/policy.js";
import { PcToWatchMessage } from "#src/protocol.js";

const relayPath = path.resolve(
  import.meta.dirname,
  "..",
  "..",
  "..",
  "hooks",
  "relay.mjs"
);

function getUnusedPort(): Promise<number> {
  return new Promise((resolve, reject) => {
    const srv = net.createServer();
    srv.unref();
    srv.on("error", reject);
    srv.listen(0, "127.0.0.1", () => {
      const addr = srv.address();
      if (!addr || typeof addr !== "object") {
        srv.close();
        reject(new Error("Failed to get ephemeral port"));
        return;
      }
      const port = addr.port;
      srv.close((err) => (err ? reject(err) : resolve(port)));
    });
  });
}

function runRelay(
  eventName: string,
  stdinBody: string,
  port: number
): Promise<{
  code: number | null;
  stdout: string;
  stderr: string;
  durationMs: number;
}> {
  return new Promise((resolve, reject) => {
    const start = Date.now();
    const child = spawn(process.execPath, [relayPath, eventName], {
      env: { ...process.env, CLAUDE_WATCH_PORT: String(port) },
      stdio: ["pipe", "pipe", "pipe"],
    });

    const stdoutChunks: Buffer[] = [];
    const stderrChunks: Buffer[] = [];

    child.stdout.on("data", (c: Buffer) => stdoutChunks.push(c));
    child.stderr.on("data", (c: Buffer) => stderrChunks.push(c));
    child.on("error", reject);
    child.on("close", (code) => {
      resolve({
        code,
        stdout: Buffer.concat(stdoutChunks).toString("utf8"),
        stderr: Buffer.concat(stderrChunks).toString("utf8"),
        durationMs: Date.now() - start,
      });
    });

    child.stdin.end(stdinBody, "utf8");
  });
}

describe("hooks/relay.mjs", () => {
  it("fails fast with exit 0 and empty output when nothing is listening", async () => {
    const unusedPort = await getUnusedPort();
    const result = await runRelay(
      "PreToolUse",
      JSON.stringify({
        tool_name: "Bash",
        tool_input: { command: "echo hi" },
      }),
      unusedPort
    );

    assert.equal(result.code, 0);
    assert.equal(result.stdout, "");
    assert.equal(result.stderr, "");
    assert.ok(
      result.durationMs < 1000,
      `Expected < 1000ms, took ${result.durationMs}ms`
    );
  });

  it("relays PreToolUse auto, danger(mode A), and watch-approved events end-to-end", async () => {
    const sent: PcToWatchMessage[] = [];
    const state = { connected: true, muted: false };

    const transport: WatchTransport = {
      isConnected: () => state.connected,
      getPortPath: () => (state.connected ? "mock" : null),
      isMuted: () => state.muted,
      send: (msg) => {
        if (!state.connected) return false;
        sent.push(msg);
        return true;
      },
    };

    const queue = new ApprovalQueue({
      timeoutMs: 3000,
      onSend: (msg) => {
        transport.send(msg);
        if (msg.type === "approval_req") {
          setTimeout(() => {
            queue.handleResponse(msg.id, "allow");
          }, 20);
        }
      },
    });

    const server = new BridgeHttpServer({
      host: "127.0.0.1",
      port: 0,
      policy: new Policy(DEFAULT_CONFIG),
      approvalQueue: queue,
      transport,
    });

    const port = await server.start();
    try {
      // 1. Auto tool -> empty stdout, WORKING state sent
      const autoRes = await runRelay(
        "PreToolUse",
        JSON.stringify({
          cwd: "C:\\repo\\demo",
          tool_name: "Read",
          tool_input: { file_path: "C:\\repo\\demo\\README.md" },
        }),
        port
      );
      assert.equal(autoRes.code, 0);
      assert.equal(autoRes.stdout, "");
      assert.equal(autoRes.stderr, "");
      assert.deepEqual(sent[sent.length - 1], {
        type: "state",
        state: "WORKING",
        tool: "Read",
        detail: "README.md",
      });

      // 2. Danger tool in Mode A -> ask JSON, WORKING with ⚠ + ALERT sent
      const dangerRes = await runRelay(
        "PreToolUse",
        JSON.stringify({
          cwd: "C:\\repo\\demo",
          tool_name: "Bash",
          tool_input: { command: "rm -rf /tmp/foo" },
        }),
        port
      );
      assert.equal(dangerRes.code, 0);
      assert.equal(dangerRes.stderr, "");
      const dangerJson = JSON.parse(dangerRes.stdout);
      assert.equal(
        dangerJson.hookSpecificOutput.permissionDecision,
        "ask"
      );
      assert.equal(
        dangerJson.hookSpecificOutput.permissionDecisionReason,
        "Dangerous operation - confirm on PC"
      );

      // 3a. Approve-class tool on PreToolUse -> passes through (Claude Code's
      //     own permission rules decide; auto-allowed calls never wait)
      const preApproveRes = await runRelay(
        "PreToolUse",
        JSON.stringify({
          cwd: "C:\\repo\\demo",
          tool_name: "Bash",
          tool_input: { command: "npm test" },
        }),
        port
      );
      assert.equal(preApproveRes.code, 0);
      assert.equal(preApproveRes.stdout, "");

      // 3b. Same tool on PermissionRequest -> allow from watch
      const approveRes = await runRelay(
        "PermissionRequest",
        JSON.stringify({
          cwd: "C:\\repo\\demo",
          tool_name: "Bash",
          tool_input: { command: "npm test" },
        }),
        port
      );
      assert.equal(approveRes.code, 0);
      assert.equal(approveRes.stderr, "");
      assert.deepEqual(JSON.parse(approveRes.stdout), {
        hookSpecificOutput: {
          hookEventName: "PermissionRequest",
          decision: { behavior: "allow" },
        },
      });

      // 3c. Danger on PermissionRequest (mode A) -> empty = PC dialog
      const dangerPermRes = await runRelay(
        "PermissionRequest",
        JSON.stringify({
          tool_name: "Bash",
          tool_input: { command: "rm -rf /tmp/foo" },
        }),
        port
      );
      assert.equal(dangerPermRes.code, 0);
      assert.equal(dangerPermRes.stdout, "");

      // 4. GET /status works
      const statusRes = await fetch(`http://127.0.0.1:${port}/status`);
      assert.equal(statusRes.status, 200);
      const statusBody = (await statusRes.json()) as {
        connected: boolean;
        port: string | null;
        muted: boolean;
        queue: number;
      };
      assert.deepEqual(statusBody, {
        connected: true,
        port: "mock",
        muted: false,
        queue: 0,
      });

      // 5. Muted -> empty (PC dialog) without queueing
      state.muted = true;
      const mutedRes = await runRelay(
        "PermissionRequest",
        JSON.stringify({
          tool_name: "Bash",
          tool_input: { command: "echo muted" },
        }),
        port
      );
      assert.equal(mutedRes.code, 0);
      assert.equal(mutedRes.stdout, "");
      state.muted = false;

      // 6. Disconnected -> empty (PC dialog) without queueing
      state.connected = false;
      const discRes = await runRelay(
        "PermissionRequest",
        JSON.stringify({
          tool_name: "Bash",
          tool_input: { command: "echo offline" },
        }),
        port
      );
      assert.equal(discRes.code, 0);
      assert.equal(discRes.stdout, "");
      state.connected = true;

      // 7. UserPromptSubmit, PostToolUse, Stop, Notification -> empty stdout + watch states
      const submitRes = await runRelay(
        "UserPromptSubmit",
        JSON.stringify({ cwd: "C:\\repo\\demo", prompt: "hello" }),
        port
      );
      assert.equal(submitRes.code, 0);
      assert.equal(submitRes.stdout, "");
      assert.deepEqual(sent[sent.length - 1], {
        type: "state",
        state: "THINKING",
      });

      const postRes = await runRelay(
        "PostToolUse",
        JSON.stringify({
          cwd: "C:\\repo\\demo",
          tool_name: "Bash",
          tool_input: { command: "npm test" },
        }),
        port
      );
      assert.equal(postRes.code, 0);
      assert.equal(postRes.stdout, "");
      assert.deepEqual(sent[sent.length - 1], {
        type: "state",
        state: "WORKING",
        tool: "Bash",
        detail: "npm test",
      });

      const stopRes = await runRelay(
        "Stop",
        JSON.stringify({ cwd: "C:\\repo\\demo" }),
        port
      );
      assert.equal(stopRes.code, 0);
      assert.equal(stopRes.stdout, "");
      assert.deepEqual(sent[sent.length - 1], {
        type: "state",
        state: "DONE",
        detail: "Task finished",
      });

      const notifRes = await runRelay(
        "Notification",
        JSON.stringify({ cwd: "C:\\repo\\demo", message: "Needs input" }),
        port
      );
      assert.equal(notifRes.code, 0);
      assert.equal(notifRes.stdout, "");
      assert.deepEqual(sent[sent.length - 1], {
        type: "state",
        state: "ALERT",
        detail: "Needs input",
      });

      // Idle prompt (also sent after an Esc interrupt) -> rest, not alert
      await runRelay(
        "Notification",
        JSON.stringify({
          message: "Claude is waiting for your input",
          notification_type: "idle_prompt",
        }),
        port
      );
      assert.deepEqual(sent[sent.length - 1], { type: "state", state: "IDLE" });

      // Claude Code closed -> rest
      await runRelay("SessionEnd", JSON.stringify({ reason: "exit" }), port);
      assert.deepEqual(sent[sent.length - 1], { type: "state", state: "IDLE" });
    } finally {
      await server.stop();
    }
  });
});
