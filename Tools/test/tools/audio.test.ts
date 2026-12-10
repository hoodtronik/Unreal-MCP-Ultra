import { describe, it, expect } from "vitest";
import { uePost, ueGet } from "../helpers.js";
import { metaSoundToSpec } from "../../src/tools/audio.js";

// Building a MetaSound goes through Python, which a commandlet does not have: see test/manual/audio-e2e.mjs.
describe("MetaSound", () => {
  it("finds node classes with their pins", async () => {
    const { nodes } = await ueGet("/api/metasound-nodes", { query: "sine", pins: "true" });
    const sine = nodes.find((n: any) => n.class === "UE.Sine.Audio");
    expect(sine.inputs).toContainEqual(expect.objectContaining({ name: "Frequency", type: "Float", default: 440 }));
    expect(sine.outputs).toContainEqual(expect.objectContaining({ name: "Audio", type: "Audio" }));
    expect((await ueGet("/api/metasound-nodes", {})).nodes.length).toBeGreaterThan(200);
  });

  it("reads a MetaSound that the engine ships", async () => {
    const d = await ueGet("/api/metasound-spec", { asset: "/Metasound/DefaultAssets/Sources/MSS_PlayRandom_Oneshot" });
    expect(d.error).toBeUndefined();
    const { spec } = metaSoundToSpec(d);
    expect(spec.oneShot).toBe(true);
    expect(spec.nodes.some((n: any) => /Wave Player/.test(n.class))).toBe(true);
    expect(spec.wires.length).toBeGreaterThan(3);
    expect(spec.wires.join()).not.toContain("?");
    expect(spec.wires.some((w: string) => w.endsWith("-> output.OnFinished"))).toBe(true);
  });

  it("rejects missing fields and wrong assets", async () => {
    expect((await ueGet("/api/metasound-spec", {})).error).toMatch(/asset/);
    expect((await ueGet("/api/metasound-spec", { asset: "/Game/Nope" })).error).toMatch(/not found/);
    expect((await ueGet("/api/metasound-spec", { asset: "/Engine/BasicShapes/Cube" })).error).toMatch(/not a MetaSound/);
    expect((await uePost("/api/render-sound", {})).error).toMatch(/sound/);
    expect((await uePost("/api/render-sound", { sound: "/Game/X", seconds: -1 })).error).toMatch(/seconds/);
    expect((await uePost("/api/render-sound", { sound: "/Game/Nope" })).error).toMatch(/not found/);
  });
});
