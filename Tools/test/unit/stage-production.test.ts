import { describe, it, expect } from "vitest";
import { meshFlags, meshMismatches, type MeshRow } from "../../src/tools/asset-ops.js";
import { changeSpec, openedElsewhere, p4Escape, parseZtag, summarizeCsv } from "../../src/tools/production-checks.js";

const mesh = (o: Partial<MeshRow> = {}): MeshRow => ({ path: "/Game/M", tris: [100], lods: 1, screen: [1], nanite: false, nanite_tris: 0, simple: 1, convex: 0,
  complexity: "default", materials: 1, empty_slots: 0, uvs: 1, size: [1, 1, 1], ...o });

describe("meshFlags", () => {
  it("leaves a healthy mesh alone", () => expect(meshFlags(mesh(), 1000)).toEqual([]));
  it("flags a heavy mesh with neither Nanite nor LODs", () => expect(meshFlags(mesh(), 50)).toEqual(["heavy, no Nanite or LODs"]));
  it("accepts heavy meshes with Nanite or LODs", () => {
    expect(meshFlags(mesh({ nanite: true }), 50)).toEqual([]);
    expect(meshFlags(mesh({ lods: 2, tris: [100, 50] }), 50)).toEqual([]);
  });
  it("flags missing collision unless triangles are used for it", () => {
    expect(meshFlags(mesh({ simple: 0 }), 1000)).toEqual(["no collision"]);
    expect(meshFlags(mesh({ simple: 0, complexity: "complex_as_simple" }), 1000)).toEqual([]);
  });
});

describe("meshMismatches", () => {
  it("is empty when everything applied", () =>
    expect(meshMismatches({ nanite: true, lods: [[1, 1], [0.5, 0.4]], collision: "box" }, mesh({ nanite: true, lods: 2, tris: [100, 50] }))).toEqual([]));
  it("reports each setting that did not stick", () =>
    expect(meshMismatches({ nanite: true, lods: [[1, 1], [0.5, 0.4]], convex: {}, collisionComplexity: "default" },
      mesh({ lods: 2, tris: [100, 100], simple: 0, complexity: "simple_as_complex" }))).toHaveLength(4));
});

describe("perforce helpers", () => {
  it("escapes p4 file syntax, percent first", () => expect(p4Escape("F:/a@b#1%*.uasset")).toBe("F:/a%40b%231%25%2A.uasset"));
  it("parses records separated by blank lines, with multi-line values", () =>
    expect(parseZtag("... change 12\r\n... desc first\r\nsecond\r\n\r\n... change 13\r\n... desc x\r\n")).toEqual([{ change: "12", desc: "first\nsecond" }, { change: "13", desc: "x" }]));
  it("names the workspace of whoever has a file open, not your own", () => {
    const rec = (client: string, action: string) => `... depotFile //d/A.umap\r\n... action ${action}\r\n... user shared\r\n... client ${client}\r\n\r\n`;
    expect([...openedElsewhere(rec("Mine", "edit") + rec("Desk_2", "edit") + rec("Desk_3", "delete"), "Mine")]).toEqual([["//d/A.umap", "shared @ Desk_2 (edit), shared @ Desk_3 (delete)"]]);
    expect(openedElsewhere(rec("Mine", "edit"), "Mine").size).toBe(0);
  });
  it("parses nothing from empty output", () => expect(parseZtag("")).toEqual([]));
  it("indents every description line so it cannot add form fields", () => expect(changeSpec("c", "u", "a\nFiles: //x")).toContain("Description:\n\ta\n\tFiles: //x\n"));
});

describe("summarizeCsv", () => {
  const head = "EVENTS,FrameTime,GameThreadTime,RenderThreadTime,GPUTime";
  const csv = (rows: string[]) => [head, ...rows, head, "[HasHeaderRowAtEnd],1"].join("\r\n");
  it("uses the slowest part per frame, not the capped frame time", () => {
    const s = summarizeCsv(csv([",33,5,2,10", ",33,5,2,40", ",33,30,2,10", ",33,5,2,10"]), 33.3, 0);
    expect(s.frames).toBe(4);
    expect(s.work!.avg).toBeCloseTo(22.5);
    expect(s.work!.over).toBe(1);
    expect(s.limiter).toBe("GPUTime");
  });
  it("skips the first frames and leaves out stats that were not recorded", () => {
    const s = summarizeCsv(csv([",90,90,90,0", ",10,5,2,0"]), 33.3, 1);
    expect(s.frames).toBe(1);
    expect(s.stats.GPUTime).toBeUndefined();
    expect(s.work!.over).toBe(0);
  });
  it("handles a capture with no frames", () => expect(summarizeCsv(csv([]), 33.3).work).toBeNull());
});
