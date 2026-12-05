import {
  ApprovalCancelMessage,
  ApprovalReqMessage,
  PermissionDecision,
} from "./protocol.js";

export interface ApprovalRequestInput {
  tool: string;
  detail: string;
  danger: boolean;
}

export interface ApprovalOutcome {
  decision: PermissionDecision;
  reason: string;
}

export interface ApprovalEntry {
  id: string;
  tool: string;
  detail: string;
  danger: boolean;
  timeoutSec: number;
  startedAt?: number;
  resolve: (outcome: ApprovalOutcome) => void;
}

export interface ApprovalQueueOptions {
  timeoutMs: number;
  onSend: (msg: ApprovalReqMessage | ApprovalCancelMessage) => void;
}

export class ApprovalQueue {
  private timeoutMs: number;
  private timeoutSec: number;
  private readonly onSend: (
    msg: ApprovalReqMessage | ApprovalCancelMessage
  ) => void;
  private readonly queue: ApprovalEntry[] = [];
  private seq = 0;
  private headTimer: ReturnType<typeof setTimeout> | null = null;

  constructor(options: ApprovalQueueOptions) {
    this.timeoutMs = options.timeoutMs;
    this.timeoutSec = Math.max(1, Math.round(options.timeoutMs / 1000));
    this.onSend = options.onSend;
  }

  /** Applies to requests enqueued from now on. */
  setTimeoutSec(sec: number): void {
    this.timeoutSec = Math.max(1, Math.round(sec));
    this.timeoutMs = this.timeoutSec * 1000;
  }

  get size(): number {
    return this.queue.length;
  }

  getHead(): { id: string; tool: string; detail: string; danger: boolean } | null {
    const head = this.queue[0];
    if (!head) return null;
    return {
      id: head.id,
      tool: head.tool,
      detail: head.detail,
      danger: head.danger,
    };
  }

  getHeadRequestMessage(): ApprovalReqMessage | null {
    const head = this.queue[0];
    if (!head) return null;
    let remainingSec = head.timeoutSec;
    if (head.startedAt !== undefined) {
      const elapsedMs = Date.now() - head.startedAt;
      remainingSec = Math.max(
        1,
        Math.ceil((this.timeoutMs - elapsedMs) / 1000)
      );
    }
    return {
      type: "approval_req",
      id: head.id,
      tool: head.tool,
      detail: head.detail,
      danger: head.danger,
      timeout: remainingSec,
    };
  }

  enqueue(input: ApprovalRequestInput): {
    id: string;
    promise: Promise<ApprovalOutcome>;
  } {
    const id = `req_${++this.seq}`;
    let resolveFn!: (outcome: ApprovalOutcome) => void;
    const promise = new Promise<ApprovalOutcome>((resolve) => {
      resolveFn = resolve;
    });

    const entry: ApprovalEntry = {
      id,
      tool: input.tool,
      detail: input.detail,
      danger: input.danger,
      timeoutSec: this.timeoutSec,
      resolve: resolveFn,
    };

    this.queue.push(entry);
    if (this.queue.length === 1) {
      this.startHead();
    }

    return { id, promise };
  }

  handleResponse(id: string, decision: string): boolean {
    const head = this.queue[0];
    if (!head || head.id !== id) {
      return false;
    }
    if (decision !== "allow" && decision !== "deny") {
      return false;
    }

    this.clearHeadTimer();
    this.queue.shift();

    const reason =
      decision === "allow"
        ? "Approved via StopWatch"
        : "Denied via StopWatch";
    head.resolve({ decision, reason });

    this.startHead();
    return true;
  }

  cancelById(id: string, reason = "cancelled"): boolean {
    const idx = this.queue.findIndex((item) => item.id === id);
    if (idx === -1) return false;

    const [removed] = this.queue.splice(idx, 1);
    if (idx === 0) {
      this.clearHeadTimer();
      this.onSend({
        type: "approval_cancel",
        id: removed.id,
        reason,
      });
      removed.resolve({
        decision: "ask",
        reason: `StopWatch approval ${reason}`,
      });
      this.startHead();
    } else {
      removed.resolve({
        decision: "ask",
        reason: `StopWatch approval ${reason}`,
      });
    }
    return true;
  }

  cancelAll(reason = "StopWatch disconnected"): void {
    this.clearHeadTimer();
    const drained = this.queue.splice(0, this.queue.length);
    for (const item of drained) {
      item.resolve({
        decision: "ask",
        reason,
      });
    }
  }

  private startHead(): void {
    const head = this.queue[0];
    if (!head) return;

    head.startedAt = Date.now();
    this.onSend({
      type: "approval_req",
      id: head.id,
      tool: head.tool,
      detail: head.detail,
      danger: head.danger,
      timeout: head.timeoutSec,
    });

    this.clearHeadTimer();
    this.headTimer = setTimeout(() => {
      this.onHeadTimeout(head.id);
    }, this.timeoutMs);
  }

  private onHeadTimeout(id: string): void {
    this.headTimer = null;
    const head = this.queue[0];
    if (!head || head.id !== id) return;

    this.queue.shift();
    this.onSend({
      type: "approval_cancel",
      id: head.id,
      reason: "timeout",
    });
    head.resolve({
      decision: "ask",
      reason: "StopWatch approval timed out",
    });

    this.startHead();
  }

  private clearHeadTimer(): void {
    if (this.headTimer !== null) {
      clearTimeout(this.headTimer);
      this.headTimer = null;
    }
  }
}
