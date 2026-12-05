import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { ProgressTracker } from "#src/progress.js";

describe("ProgressTracker", () => {
  it("is unknown without a list", () => {
    assert.equal(new ProgressTracker().percent(), undefined);
  });
  it("follows TodoWrite lists", () => {
    const p = new ProgressTracker();
    p.observe("TodoWrite", { todos: [{ status: "completed" }, { status: "in_progress" }, { status: "pending" }, { status: "pending" }] });
    assert.equal(p.percent(), 25);
    p.observe("TodoWrite", { todos: [{ status: "completed" }, { status: "completed" }, { status: "completed" }, { status: "in_progress" }] });
    assert.equal(p.percent(), 75);
  });
  it("follows TaskCreate/TaskUpdate and resets", () => {
    const p = new ProgressTracker();
    p.observe("TaskCreate", { subject: "a" }, "Task #1 created successfully");
    p.observe("TaskCreate", { subject: "b" }, { task: { id: "2" } });
    assert.equal(p.percent(), 0);
    p.observe("TaskUpdate", { taskId: "1", status: "completed" });
    assert.equal(p.percent(), 50);
    p.observe("TaskUpdate", { taskId: "2", status: "deleted" });
    assert.equal(p.percent(), 100);
    p.reset();
    assert.equal(p.percent(), undefined);
  });
});
