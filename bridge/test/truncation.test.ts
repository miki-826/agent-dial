import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  MAX_NDJSON_BYTES,
  serializeNdjsonLine,
  StateMessage,
} from "#src/protocol.js";

describe("NDJSON UTF-8 byte truncation", () => {
  it("keeps Japanese detail over 1024 bytes <= 1024 bytes as full NDJSON and valid UTF-8", () => {
    const longJapanese = "日本語の非常に長いツール詳細テキストテストです。".repeat(40);
    assert.ok(Buffer.byteLength(longJapanese, "utf8") > 1024);

    const msg: StateMessage = {
      type: "state",
      state: "WORKING",
      tool: "Bash",
      detail: longJapanese,
    };

    const line = serializeNdjsonLine(msg);
    const bytes = Buffer.from(line, "utf8");

    assert.ok(
      bytes.length <= MAX_NDJSON_BYTES,
      `Expected <= ${MAX_NDJSON_BYTES} bytes, got ${bytes.length}`
    );
    assert.ok(line.endsWith("\n"));

    // Verify strictly valid UTF-8 (no split multibyte sequences)
    const decoder = new TextDecoder("utf-8", { fatal: true });
    const decoded = decoder.decode(bytes);
    assert.equal(decoded, line);
    assert.ok(!decoded.includes("\uFFFD"));

    // Verify valid JSON with ellipsis suffix
    const parsed = JSON.parse(decoded) as StateMessage;
    assert.equal(parsed.type, "state");
    assert.equal(parsed.state, "WORKING");
    assert.equal(parsed.tool, "Bash");
    assert.ok(parsed.detail?.endsWith("…"));
    assert.ok((parsed.detail?.length ?? 0) > 10);
  });

  it("handles emoji surrogate pairs and JSON-escaped characters without exceeding 1024 bytes", () => {
    const mixed = '🚀 "quote" \\ backslash あいうえお '.repeat(80);
    const msg: StateMessage = {
      type: "state",
      state: "ALERT",
      detail: mixed,
    };

    const line = serializeNdjsonLine(msg);
    const bytes = Buffer.from(line, "utf8");

    assert.ok(
      bytes.length <= MAX_NDJSON_BYTES,
      `Expected <= ${MAX_NDJSON_BYTES} bytes, got ${bytes.length}`
    );

    const decoder = new TextDecoder("utf-8", { fatal: true });
    const decoded = decoder.decode(bytes);
    const parsed = JSON.parse(decoded) as StateMessage;
    assert.ok(parsed.detail?.endsWith("…"));
    // No lone surrogates
    for (let i = 0; i < (parsed.detail?.length ?? 0); i++) {
      const code = parsed.detail!.charCodeAt(i);
      if (code >= 0xd800 && code <= 0xdbff) {
        const next = parsed.detail!.charCodeAt(i + 1);
        assert.ok(next >= 0xdc00 && next <= 0xdfff, "Unpaired high surrogate");
        i++;
      } else {
        assert.ok(!(code >= 0xdc00 && code <= 0xdfff), "Unpaired low surrogate");
      }
    }
  });

  it("leaves short messages untouched", () => {
    const msg: StateMessage = {
      type: "state",
      state: "WORKING",
      tool: "Read",
      detail: "src/index.ts",
    };
    const line = serializeNdjsonLine(msg);
    assert.equal(
      line,
      '{"type":"state","state":"WORKING","tool":"Read","detail":"src/index.ts"}\n'
    );
  });
});
