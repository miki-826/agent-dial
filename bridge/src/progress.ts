/**
 * Estimates "how close to done" from Claude's TODO list, the only signal of
 * remaining work that the hooks expose. Understands both the TodoWrite tool
 * (whole list each call) and TaskCreate/TaskUpdate (one task per call).
 */
export class ProgressTracker {
  private todoTotal = 0;
  private todoDone = 0;
  private tasks = new Map<string, string>(); // taskId -> status
  private pendingCreates = 0; // TaskCreate calls whose id we never saw

  reset(): void {
    this.todoTotal = 0;
    this.todoDone = 0;
    this.tasks.clear();
    this.pendingCreates = 0;
  }

  /** Feed a PostToolUse event. */
  observe(tool: string, input: unknown, response?: unknown): void {
    const inp = (input ?? {}) as Record<string, unknown>;
    if (tool === "TodoWrite" && Array.isArray(inp.todos)) {
      const todos = inp.todos as Array<{ status?: unknown }>;
      this.todoTotal = todos.length;
      this.todoDone = todos.filter((t) => t?.status === "completed").length;
      return;
    }
    if (tool === "TaskCreate") {
      const id = findTaskId(response);
      if (id) this.tasks.set(id, "pending");
      else this.pendingCreates++;
      return;
    }
    if (tool === "TaskUpdate") {
      const id = inp.taskId ?? inp.task_id ?? inp.id;
      const status = inp.status;
      if (typeof id !== "string" && typeof id !== "number") return;
      const key = String(id);
      if (status === "deleted") {
        this.tasks.delete(key);
      } else if (typeof status === "string") {
        if (!this.tasks.has(key) && this.pendingCreates > 0) this.pendingCreates--;
        this.tasks.set(key, status);
      }
    }
  }

  /** 0-100, or undefined when there is no list to go by. */
  percent(): number | undefined {
    let total = this.todoTotal;
    let done = this.todoDone;
    if (total === 0) {
      total = this.tasks.size + this.pendingCreates;
      done = [...this.tasks.values()].filter((s) => s === "completed").length;
    }
    if (total === 0) return undefined;
    return Math.max(0, Math.min(100, Math.round((done * 100) / total)));
  }
}

function findTaskId(response: unknown): string | undefined {
  if (response == null) return undefined;
  if (typeof response === "object") {
    const r = response as Record<string, unknown>;
    for (const k of ["taskId", "task_id", "id"]) {
      const v = r[k];
      if (typeof v === "string" || typeof v === "number") return String(v);
    }
    const task = r.task as Record<string, unknown> | undefined;
    if (task && (typeof task.id === "string" || typeof task.id === "number")) return String(task.id);
  }
  const m = /#(\d+)/.exec(typeof response === "string" ? response : JSON.stringify(response));
  return m ? m[1] : undefined;
}
