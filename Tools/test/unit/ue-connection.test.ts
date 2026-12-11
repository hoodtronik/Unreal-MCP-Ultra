import { afterAll, beforeAll, describe, expect, it, vi } from "vitest";
import * as http from "node:http";
import type { AddressInfo } from "node:net";

// UE closes idle keep-alive sockets right after a long blocking call; a reused one fails with ECONNRESET.
describe("editor connections", () => {
  const seen: (string | undefined)[] = [];
  const server = http.createServer((req, res) => { seen.push(req.headers.connection); req.resume(); res.end("{}"); });
  beforeAll(async () => {
    await new Promise<void>((r) => server.listen(0, () => r()));
    vi.stubEnv("UE_PORT", String((server.address() as AddressInfo).port));
    vi.resetModules();
  });
  afterAll(() => { vi.unstubAllEnvs(); server.close(); });

  it("never reuses a socket", async () => {
    const ue = await import("../../src/ue-bridge.js");
    await ue.getUEHealth();
    await ue.ueGet("/api/x");
    await ue.uePost("/api/x", {});
    expect(seen).toEqual(["close", "close", "close"]);
  });
});

// An editor whose plugin predates a route answers 404 with no `error`; tools crashed reading the missing data.
// A busy editor misses the 2 s health check; ensureUE must wait for it, not try to spawn a commandlet.
describe("old plugin routes and busy editors", () => {
  let healthDelay = 0;
  const server = http.createServer((req, res) => {
    req.resume();
    if (req.url?.startsWith("/api/health")) {
      setTimeout(() => res.end(JSON.stringify({ status: "ok", mode: "editor", blueprintCount: 0, mapCount: 0 })), healthDelay);
    } else {
      res.statusCode = 404;
      res.end(JSON.stringify({ errorCode: "errors.com.epicgames.httpserver.route_handler_not_found" }));
    }
  });
  beforeAll(async () => {
    await new Promise<void>((r) => server.listen(0, () => r()));
    vi.stubEnv("UE_PORT", String((server.address() as AddressInfo).port));
    vi.stubEnv("UE_PROJECT_DIR", "Z:/no-such-project-dir");
    vi.resetModules();
  });
  afterAll(() => { vi.unstubAllEnvs(); server.close(); });

  it("turns a missing route into an error naming the old plugin", async () => {
    const ue = await import("../../src/ue-bridge.js");
    const got = await ue.ueGet("/api/graph-spec", { blueprint: "X" });
    expect(got.error).toMatch(/no \/api\/graph-spec route.*older than this MCP server/);
    const posted = await ue.uePost("/api/apply-graph-spec", {});
    expect(posted.error).toMatch(/no \/api\/apply-graph-spec route/);
  });

  it("waits for a slow editor instead of spawning a commandlet", async () => {
    const ue = await import("../../src/ue-bridge.js");
    healthDelay = 3000;
    try {
      expect(await ue.ensureUE()).toBeNull();
      expect(ue.state.editorMode).toBe(true);
    } finally { healthDelay = 0; }
  }, 20000);
});
