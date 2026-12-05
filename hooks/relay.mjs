import http from "node:http";

const DEFAULT_PORT = 17321;
const CONNECT_TIMEOUT_MS = 300;
const PRE_TOOL_USE_TIMEOUT_MS = 44_000;
const OTHER_EVENT_TIMEOUT_MS = 4_000;

let finished = false;

function exitSilent() {
  if (finished) return;
  finished = true;
  process.exit(0);
}

process.on("uncaughtException", exitSilent);
process.on("unhandledRejection", exitSilent);

function parsePort() {
  const raw = process.env.CLAUDE_WATCH_PORT;
  if (!raw) return DEFAULT_PORT;
  const parsed = Number.parseInt(raw, 10);
  if (!Number.isInteger(parsed) || parsed <= 0 || parsed > 65535) {
    return DEFAULT_PORT;
  }
  return parsed;
}

function readStdin() {
  return new Promise((resolve) => {
    const chunks = [];
    process.stdin.on("data", (chunk) => {
      chunks.push(typeof chunk === "string" ? Buffer.from(chunk, "utf8") : chunk);
    });
    process.stdin.on("end", () => {
      resolve(Buffer.concat(chunks));
    });
    process.stdin.on("error", () => {
      resolve(Buffer.concat(chunks));
    });
  });
}

async function main() {
  const eventName = process.argv[2];
  if (!eventName) {
    exitSilent();
    return;
  }

  const body = await readStdin();
  const port = parsePort();
  const responseTimeoutMs =
    eventName === "PreToolUse" || eventName === "PermissionRequest" ? PRE_TOOL_USE_TIMEOUT_MS : OTHER_EVENT_TIMEOUT_MS;

  let connectTimer = null;
  let responseTimer = null;
  let req = null;

  const cleanupTimers = () => {
    if (connectTimer !== null) {
      clearTimeout(connectTimer);
      connectTimer = null;
    }
    if (responseTimer !== null) {
      clearTimeout(responseTimer);
      responseTimer = null;
    }
  };

  const fail = () => {
    cleanupTimers();
    if (req && !req.destroyed) {
      req.destroy();
    }
    exitSilent();
  };

  const startResponseTimer = () => {
    if (finished || responseTimer !== null) return;
    responseTimer = setTimeout(fail, responseTimeoutMs);
  };

  connectTimer = setTimeout(fail, CONNECT_TIMEOUT_MS);

  req = http.request(
    {
      hostname: "127.0.0.1",
      port,
      path: `/hook/${encodeURIComponent(eventName)}`,
      method: "POST",
      headers: {
        "Content-Type": "application/json",
        "Content-Length": body.length,
        Connection: "close",
      },
    },
    (res) => {
      if (connectTimer !== null) {
        clearTimeout(connectTimer);
        connectTimer = null;
      }
      startResponseTimer();

      if (res.statusCode !== 200) {
        res.resume();
        fail();
        return;
      }

      const responseChunks = [];
      res.on("data", (chunk) => {
        responseChunks.push(
          typeof chunk === "string" ? Buffer.from(chunk, "utf8") : chunk
        );
      });
      res.on("error", fail);
      res.on("end", () => {
        cleanupTimers();
        if (finished) return;
        finished = true;
        const output = Buffer.concat(responseChunks);
        if (output.length > 0) {
          process.stdout.write(output, () => {
            process.exit(0);
          });
        } else {
          process.exit(0);
        }
      });
    }
  );

  req.on("socket", (socket) => {
    if (!socket.connecting) {
      if (connectTimer !== null) {
        clearTimeout(connectTimer);
        connectTimer = null;
      }
      startResponseTimer();
    } else {
      socket.once("connect", () => {
        if (connectTimer !== null) {
          clearTimeout(connectTimer);
          connectTimer = null;
        }
        startResponseTimer();
      });
    }
  });

  req.on("error", fail);
  req.end(body);
}

main().catch(exitSilent);
