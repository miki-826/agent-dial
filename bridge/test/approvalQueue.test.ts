import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { ApprovalQueue } from "#src/approvalQueue.js";
import { ApprovalCancelMessage, ApprovalReqMessage } from "#src/protocol.js";

describe("ApprovalQueue", () => {
  it("processes requests strictly in FIFO order, sending only the head", async () => {
    const sent: Array<ApprovalReqMessage | ApprovalCancelMessage> = [];
    const queue = new ApprovalQueue({
      timeoutMs: 5000,
      onSend: (msg) => sent.push(msg),
    });

    const first = queue.enqueue({
      tool: "Bash",
      detail: "echo first",
      danger: false,
    });
    const second = queue.enqueue({
      tool: "Edit",
      detail: "src/app.ts",
      danger: false,
    });

    assert.equal(queue.size, 2);
    assert.equal(sent.length, 1);
    assert.equal(sent[0].type, "approval_req");
    assert.equal(sent[0].id, first.id);

    // Out-of-order response for second must be ignored while first is head
    assert.equal(queue.handleResponse(second.id, "allow"), false);
    assert.equal(queue.size, 2);

    // Approve first -> resolves first, immediately sends second
    assert.equal(queue.handleResponse(first.id, "allow"), true);
    const res1 = await first.promise;
    assert.equal(res1.decision, "allow");
    assert.equal(res1.reason, "Approved via StopWatch");

    assert.equal(queue.size, 1);
    assert.equal(sent.length, 2);
    assert.equal(sent[1].type, "approval_req");
    assert.equal(sent[1].id, second.id);

    // Deny second
    assert.equal(queue.handleResponse(second.id, "deny"), true);
    const res2 = await second.promise;
    assert.equal(res2.decision, "deny");
    assert.equal(res2.reason, "Denied via StopWatch");
    assert.equal(queue.size, 0);
  });

  it("times out head with approval_cancel and ask, then advances to next item", async () => {
    const sent: Array<ApprovalReqMessage | ApprovalCancelMessage> = [];
    const queue = new ApprovalQueue({
      timeoutMs: 80,
      onSend: (msg) => sent.push(msg),
    });

    const first = queue.enqueue({
      tool: "Bash",
      detail: "sleep 1",
      danger: false,
    });
    const second = queue.enqueue({
      tool: "Bash",
      detail: "echo next",
      danger: false,
    });

    const res1 = await first.promise;
    assert.equal(res1.decision, "ask");

    assert.equal(sent.length, 3);
    assert.equal(sent[0].type, "approval_req");
    assert.equal(sent[0].id, first.id);
    assert.equal(sent[1].type, "approval_cancel");
    assert.equal(sent[1].id, first.id);
    assert.equal((sent[1] as ApprovalCancelMessage).reason, "timeout");
    assert.equal(sent[2].type, "approval_req");
    assert.equal(sent[2].id, second.id);

    queue.handleResponse(second.id, "allow");
    const res2 = await second.promise;
    assert.equal(res2.decision, "allow");
    assert.equal(queue.size, 0);
  });

  it("resolves all pending approvals with ask on disconnect (cancelAll)", async () => {
    const sent: Array<ApprovalReqMessage | ApprovalCancelMessage> = [];
    const queue = new ApprovalQueue({
      timeoutMs: 5000,
      onSend: (msg) => sent.push(msg),
    });

    const a = queue.enqueue({ tool: "Bash", detail: "cmd 1", danger: false });
    const b = queue.enqueue({ tool: "Bash", detail: "cmd 2", danger: false });
    const c = queue.enqueue({ tool: "Edit", detail: "a.ts", danger: true });

    assert.equal(queue.size, 3);
    queue.cancelAll("StopWatch disconnected");
    assert.equal(queue.size, 0);

    const results = await Promise.all([a.promise, b.promise, c.promise]);
    for (const r of results) {
      assert.equal(r.decision, "ask");
    }
  });
});
