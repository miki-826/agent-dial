import path from "node:path";
import { ApprovalQueue } from "./approvalQueue.js";
import { BridgeHttpServer } from "./httpServer.js";
import { loadConfig, Policy } from "./policy.js";
import { StateMessage } from "./protocol.js";
import { SerialManager } from "./serialManager.js";
import { WatchSettingsStore } from "./watchSettings.js";

interface CliArgs {
  mock: boolean;
  portOverride?: string;
  configPath: string;
}

function parseArgs(argv: string[]): CliArgs {
  const defaultConfigPath = path.resolve(
    import.meta.dirname,
    "..",
    "config.json"
  );
  const args: CliArgs = {
    mock: false,
    configPath: defaultConfigPath,
  };

  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "--mock") {
      args.mock = true;
    } else if (arg === "--port" && i + 1 < argv.length) {
      args.portOverride = argv[++i];
    } else if (arg.startsWith("--port=")) {
      args.portOverride = arg.slice("--port=".length);
    } else if (arg === "--config" && i + 1 < argv.length) {
      args.configPath = path.resolve(argv[++i]);
    } else if (arg.startsWith("--config=")) {
      args.configPath = path.resolve(arg.slice("--config=".length));
    }
  }

  return args;
}

async function main(): Promise<void> {
  const cli = parseArgs(process.argv.slice(2));
  const config = loadConfig(cli.configPath);
  if (cli.portOverride) {
    config.port = cli.portOverride;
  }

  let currentProject = "";
  let currentState: StateMessage | null = null;

  const policy = new Policy(config);

  // Menu settings from the watch, kept next to config.json.
  const settings = new WatchSettingsStore(
    path.join(path.dirname(cli.configPath), "watch-settings.json"),
    { timeout: config.approvalTimeoutSec }
  );

  let serialManager!: SerialManager;
  const approvalQueue = new ApprovalQueue({
    timeoutMs: settings.get().timeout * 1000,
    onSend: (msg) => {
      serialManager.send(msg);
    },
  });

  serialManager = new SerialManager(
    {
      port: config.port,
      baudRate: config.baudRate,
      dtr: config.dtr,
      rts: config.rts,
      mock: cli.mock,
      settings,
    },
    {
      getProject: () => currentProject,
      getHeadApprovalId: () => approvalQueue.getHead()?.id ?? null,
      onReady: () => {
        if (currentState) {
          serialManager.send(currentState);
        }
        const headReq = approvalQueue.getHeadRequestMessage();
        if (headReq) {
          serialManager.send(headReq);
        }
      },
      onApprovalRes: (id, decision) => {
        approvalQueue.handleResponse(id, decision);
      },
      onSettingsChanged: (s) => {
        approvalQueue.setTimeoutSec(s.timeout);
      },
      onDisconnect: () => {
        approvalQueue.cancelAll("StopWatch disconnected");
      },
    }
  );

  const httpPort = Number.parseInt(process.env.CLAUDE_WATCH_PORT ?? "17321", 10);
  const httpServer = new BridgeHttpServer({
    host: "127.0.0.1",
    port: Number.isInteger(httpPort) && httpPort > 0 ? httpPort : 17321,
    policy,
    approvalQueue,
    transport: serialManager,
    onProjectChange: (project) => {
      currentProject = project;
    },
    onStateChange: (state) => {
      currentState = state;
    },
  });

  const listeningPort = await httpServer.start();
  console.log(
    `[bridge] HTTP listening on http://127.0.0.1:${listeningPort} (dangerMode=${config.dangerMode}, timeout=${settings.get().timeout}s)`
  );

  serialManager.start();

  const shutdown = async () => {
    console.log("[bridge] shutting down...");
    approvalQueue.cancelAll("Bridge shutting down");
    serialManager.stop();
    await httpServer.stop();
    process.exit(0);
  };

  process.once("SIGINT", () => {
    void shutdown();
  });
  process.once("SIGTERM", () => {
    void shutdown();
  });
}

main().catch((err) => {
  console.error("[bridge] fatal error:", err);
  process.exit(1);
});
