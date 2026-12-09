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
