import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { runPose, type PoseResult } from "./posing.js";

// CLAUDE-NOTE (2026-10-21): IK Rig / IK Retargeter / Pose Asset tools over the run_python bridge
// (Tools/python/ue_retarget.py). Verified live on UE 5.6.1 retargeting Manny -> a Fab character with a custom
// 'girl02_*' skeleton and a scaled glTF root. retarget_animations VERIFIES its output from the animation data
// (limb motion vs. source + rendered pelvis height) instead of trusting duplicate_and_retarget's return. The
// metric was calibrated on known answers: self-compare 0.0 / 0.0, good retarget 3.4 deg / 0.0, known-broken
// (pelvis collapsed by the root scale) height diff 1.185, wrong clip 11.8 deg.

const LIB = "ue_retarget.py";
const MAX_MOTION_ERR_DEG = 6;
const MAX_HEIGHT_DIFF = 0.05;

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

async function run(call: string, params: Record<string, unknown>): Promise<PoseResult> {
  return runPose(call, params, LIB);
}

/** Verdict for one compare() result. Exported for tests. */
export function retargetVerdict(c: PoseResult): { ok: boolean; reasons: string[] } {
  if (!c.ok) return { ok: false, reasons: [c.error ?? "compare failed"] };
  const reasons: string[] = [];
  // CLAUDE-NOTE (2026-10-21, live): motion error is measured from each skeleton's OWN reference pose, so an aligned
  // retarget pose (which deliberately overrides the target's A/T pose) raised it 1.6 -> 4.5 deg while the limbs
  // actually matched far better (abs angle 14 -> 1 deg). Either measure close enough is a pass.
  const err = Math.min(c.mean_motion_err_deg, c.mean_abs_angle_deg ?? Infinity);
  if (err > MAX_MOTION_ERR_DEG)
    reasons.push(`limbs move differently from the source (motion ${c.mean_motion_err_deg} / absolute ${c.mean_abs_angle_deg} deg, both > ${MAX_MOTION_ERR_DEG})`);
  if (c.pelvis_height_max_diff > MAX_HEIGHT_DIFF)
    reasons.push(`pelvis height off by ${(c.pelvis_height_max_diff * 100).toFixed(0)}% of leg height (sunk/floating - scaled root or wrong retarget root?)`);
  return { ok: reasons.length === 0, reasons };
}

const MAX_PALM_DEG = 22, MAX_POINT_DEG = 15, MAX_CURL_DEG = 12;

/** What is wrong with the hands, from hand_fidelity(); calibration is noted there. Exported for tests. */
export function handReasons(h: PoseResult): string[] {
  if (!h.ok) return [];
  const bad: string[] = [];
  if (h.palm > MAX_PALM_DEG || h.point > MAX_POINT_DEG) bad.push(`hands turned away from the source's (palm ${h.palm}, pointing ${h.point} deg)`);
  if (h.curl > MAX_CURL_DEG) bad.push(`fingers bent differently (${h.curl} deg)`);
  return bad;
}

interface PoseCheck { abs: number; feet: number; hands: number }

/** Is the aligned retarget pose worth keeping? Exported for tests. */
export function alignmentIsBetter(before: PoseCheck, after: PoseCheck): boolean {
  const handsFixed = after.hands < before.hands - 5 && after.abs <= before.abs + 1;
  return after.feet <= before.feet + 0.5 && after.hands <= before.hands + 3 && (after.abs < before.abs || handsFixed);
}

export function registerRetargetTools(server: McpServer): void {
  server.tool(
    "ikrig_create",
    "Create (or reuse) an IK Rig for a skeletal mesh with retarget chains. Epic-template skeletons (Manny/Quinn, " +
      "MetaHuman, ...) use UE's auto definition + auto full-body IK. Custom skeletons, where auto fails, are mapped " +
      "by bone-name stem against templateRig (strips prefixes like 'mixamorig_' / 'girl02_' and export indices like " +
      "'_048'). Reports chains, IK goals and the skeleton's root scale (non-1 root scale breaks pelvis retargeting; " +
      "retarget_setup compensates).",
    {
      mesh: z.string().describe("SkeletalMesh path."),
      path: z.string().describe("IK Rig asset path to create, e.g. '/Game/Retarget/IK_Hero'."),
      templateRig: z.string().optional().describe("IK Rig to copy chain names/bone stems from when auto fails (e.g. a Manny IK Rig made with this tool)."),
      prefix: z.string().optional().describe("Bone-name prefix to strip when mapping by name, if not auto-detected."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await run("create_ik_rig(P['mesh'], P['path'], P['tpl'], P['prefix'])",
        { mesh: a.mesh, path: a.path, tpl: a.templateRig ?? null, prefix: a.prefix ?? null });
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const lines = [
        `${r.created ? "Created" : "Reused"} ${r.rig} (${r.method}): root '${r.retarget_root}', ${r.chains.length} chains, ` +
          `${r.goals.length} IK goals, ${r.solvers} solver(s). Root scale ${r.root_scale}${Math.abs(r.root_scale - 1) > 1e-3 ? " - NON-UNIT (scaled import)" : ""}.`,
      ];
      for (const c of r.chains) lines.push(`  ${c.chain}: ${c.start} -> ${c.end}${c.goal !== "None" ? `  goal ${c.goal}` : ""}`);
      if (r.unmapped?.length) lines.push(`Not mapped (no matching bones): ${r.unmapped.join(", ")}`);
      return text(lines.join("\n"), r.chains.length === 0);
    },
  );

  server.tool(
    "retarget_setup",
    "Create (or update) an IK Retargeter between two IK Rigs: default op stack, chains auto-mapped by name, preview " +
      "meshes, and - when the target skeleton has a scaled root bone (Fab/glTF imports) - the Pelvis Motion op " +
      "scaled by 1/root scale, without which the retargeted character sinks into the floor (measured: pelvis at " +
      "1 cm instead of 106). Reports the chain map and any unmapped target chains.",
    {
      path: z.string().describe("Retargeter asset path, e.g. '/Game/Retarget/RTG_Manny_To_Hero'."),
      sourceRig: z.string(),
      targetRig: z.string(),
      sourceMesh: z.string().optional(),
      targetMesh: z.string().optional().describe("Needed for the scaled-root check."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await run("create_retargeter(P['path'], P['s'], P['t'], P['sm'], P['tm'])",
        { path: a.path, s: a.sourceRig, t: a.targetRig, sm: a.sourceMesh ?? null, tm: a.targetMesh ?? null });
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const lines = [`${r.created ? "Created" : "Updated"} ${r.retargeter}. Ops: ${r.ops.join(" > ")}.`];
      const mapped = Object.entries(r.chain_map as Record<string, string>);
      lines.push(`Chains mapped: ${mapped.length - r.unmapped_target_chains.length}/${mapped.length}` +
        (r.unmapped_target_chains.length ? ` (unmapped: ${r.unmapped_target_chains.join(", ")})` : ""));
      if (r.root_scale_compensation) lines.push(`Scaled target root ${r.root_scale_compensation.root_scale.toFixed(6)} -> Pelvis Motion scale ${r.root_scale_compensation.pelvis_scale}.`);
      if (!a.targetMesh) lines.push("No targetMesh given: scaled-root check skipped.");
      return text(lines.join("\n"));
    },
  );

  server.tool(
    "retarget_animations",
    "Retarget animation clips, or a whole folder of them, through an IK Retargeter into a folder, then VERIFY each output " +
      "from its animation data: per-limb motion error vs. the source (facing and A/T-pose reference differences removed), rendered " +
      "pelvis height relative to each skeleton's reference, and the HANDS: where the palms face, where they point, how far the " +
      "fingers bend. ok only if mean motion error <= 6 deg, pelvis height within 5% and the hands match. Hands that are off mean " +
      "the retarget pose needs retarget_align_pose, or chains were not matched by exact name.",
    {
      anims: z.array(z.string()).min(1).max(200).optional().describe("Source clips. Or give folder."),
      folder: z.string().optional().describe("Take every clip in this content folder that was made for sourceMesh's skeleton."),
      sourceMesh: z.string(),
      targetMesh: z.string(),
      retargeter: z.string(),
      outFolder: z.string().describe("Destination folder, e.g. '/Game/Retarget/Anims'."),
      suffix: z.string().optional().describe("Name suffix for outputs (default '_RTG'). Existing outputs are replaced."),
      samples: z.number().int().min(1).max(30).optional().describe("Frames sampled per clip for verification (default 5)."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      let anims = a.anims ?? [];
      if (a.folder) {
        const f = await run("clips_in(P['folder'], P['sm'])", { folder: a.folder, sm: a.sourceMesh });
        if (!f.ok) return text(`Error: ${f.error}`, true);
        anims = [...anims, ...(f.clips as string[]).filter((c) => !anims.includes(c))];
        if (!anims.length) return text(`Error: no clips for the skeleton of ${a.sourceMesh} in ${a.folder}${f.other_skeleton ? ` (${f.other_skeleton} for other skeletons)` : ""}.`, true);
      }
      if (!anims.length) return text("Error: give 'anims' or 'folder'.", true);
      const lines: string[] = [];
      let bad = 0, made = 0;
      // CLAUDE-NOTE (2027-01-02): a few clips per request. One request may last 300 s, and a folder can hold hundreds.
      for (let at = 0; at < anims.length; at += 10) {
        const part = anims.slice(at, at + 10);
        const r = await run("retarget(P['anims'], P['sm'], P['tm'], P['rtg'], P['out'], P['suffix'])",
          { anims: part, sm: a.sourceMesh, tm: a.targetMesh, rtg: a.retargeter, out: a.outFolder, suffix: a.suffix ?? "_RTG" });
        if (!r.ok) {
          bad += part.length;
          lines.push(...part.map((p) => `FAILED  ${p}: ${r.error}`));
          continue;
        }
        const end = a.suffix ?? "_RTG";
        for (const src of part) {
          const out = (r.outputs as string[]).find((o) => o.endsWith(`/${src.split("/").pop()}${end}`));
          if (!out) { bad++; lines.push(`FAILED  ${src}: no output`); continue; }
          made++;
          const pair = { s: src, t: out, sm: a.sourceMesh, tm: a.targetMesh, n: a.samples ?? 5 };
          const c = await run("compare(P['s'], P['t'], P['sm'], P['tm'], P['n'])", pair);
          const v = retargetVerdict(c);
          // CLAUDE-NOTE: feet relative to the pelvis vs the height-scaled source - what leg IK goals fix (informational).
          const f = await run("foot_fidelity(P['s'], P['t'], P['sm'], P['tm'])", pair);
          const h = await run("hand_fidelity(P['s'], P['t'], P['sm'], P['tm'], P['n'])", pair);
          const reasons = [...v.reasons, ...handReasons(h)];
          if (reasons.length) bad++;
          lines.push(`${reasons.length ? "BAD" : "ok"}  ${out}  motion err ${c.mean_motion_err_deg ?? "?"} deg (absolute ${c.mean_abs_angle_deg ?? "?"}), pelvis height diff ${c.pelvis_height_max_diff ?? "?"}` +
            (f.ok ? `, feet ${f.foot_err_mean} cm mean / ${f.foot_err_max} max from the scaled source` : "") +
            (h.ok ? `, hands: palm ${h.palm} / pointing ${h.point} / finger bend ${h.curl} deg` : "") +
            (reasons.length ? `  - ${reasons.join("; ")}` : ""));
        }
      }
      lines.unshift(`Retargeted ${made}/${anims.length} clip(s); ${anims.length - bad} verified.`);
      const ik = await run("ik_status(P['rtg'])", { rtg: a.retargeter });
      if (ik.ok) lines.splice(1, 0, ik.ik_active
        ? `Leg/arm IK active: goals ${ik.goals.join(", ")} on chains ${ik.ik_chains.join(", ")}.`
        : `Leg IK OFF: the target IK Rig has ${ik.goals.length} goal(s) and ${ik.solvers} solver(s) - limbs are FK only (custom skeletons get no goals; see the feet error).`);
      return text(lines.join("\n"), bad > 0);
    },
  );

  server.tool(
    "retarget_align_pose",
    "Fix A-pose vs T-pose (and other rest-pose) differences: make an auto-aligned RETARGET POSE on the target (or " +
      "source) of an IK Retargeter, then A/B it on a check clip - retarget before and after, compare absolute limb " +
      "angles, feet and hands vs the source - and keep it only if it measures better (else the previous pose is restored). " +
      "bones 'limbs' leaves the back alone, which MetaHumans want.",
    {
      retargeter: z.string(),
      checkAnim: z.string().describe("Source clip used for the A/B check (e.g. a walk)."),
      sourceMesh: z.string(),
      targetMesh: z.string(),
      side: z.enum(["target", "source"]).optional().describe("Which side's pose to align (default target)."),
      name: z.string().optional().describe("Retarget pose name (default 'MCP Aligned'; reset and re-aligned if it exists)."),
      method: z.enum(["chain_to_chain", "mesh_to_mesh"]).optional(),
      bones: z.enum(["all", "limbs"]).optional().describe("'limbs' = arms, legs and fingers only. 'all' (default) also lines up the spine, which bends a character whose back is shaped differently."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const side = a.side ?? "target";
      const folder = a.retargeter.replace(/\/[^/]+$/, "") + "/_AlignCheck";
      const measure = async (suffix: string) => {
        const r = await run("retarget(P['anims'], P['sm'], P['tm'], P['rtg'], P['out'], P['suffix'])",
          { anims: [a.checkAnim], sm: a.sourceMesh, tm: a.targetMesh, rtg: a.retargeter, out: folder, suffix });
        if (!r.ok) return { ok: false as const, error: r.error, out: undefined as string | undefined };
        const out = r.outputs[0] as string;
        const c = await run("compare(P['s'], P['t'], P['sm'], P['tm'], 5)", { s: a.checkAnim, t: out, sm: a.sourceMesh, tm: a.targetMesh });
        const f = await run("foot_fidelity(P['s'], P['t'], P['sm'], P['tm'])", { s: a.checkAnim, t: out, sm: a.sourceMesh, tm: a.targetMesh });
        const h = await run("hand_fidelity(P['s'], P['t'], P['sm'], P['tm'])", { s: a.checkAnim, t: out, sm: a.sourceMesh, tm: a.targetMesh });
        return { ok: c.ok && f.ok, error: c.error ?? f.error, out, abs: c.mean_abs_angle_deg as number, absBy: c.abs_angle_deg, feet: f.foot_err_mean as number, hands: h.ok ? Math.max(h.palm, h.point) : 0 };
      };
      const before = await measure("_Before");
      if (!before.ok) return text(`Error measuring the current pose: ${before.error}`, true);
      const al = await run("align_retarget_pose(P['rtg'], P['side'], P['name'], P['m'], P['bones'], P['mesh'])",
        { rtg: a.retargeter, side, name: a.name ?? "MCP Aligned", m: a.method ?? "chain_to_chain", bones: a.bones ?? "all", mesh: side === "target" ? a.targetMesh : a.sourceMesh });
      if (!al.ok) return text(`Error: ${al.error}`, true);
      const after = await measure("_After");
      await run("delete_assets(P['p'])", { p: [before.out, after.out].filter(Boolean) });
      if (!after.ok) return text(`Error measuring the aligned pose: ${after.error}`, true);
      const better = alignmentIsBetter(before as PoseCheck, after as PoseCheck);
      const lines = [
        `Before ('${al.previous}'): absolute limb angle ${before.abs} deg, feet ${before.feet} cm, hands ${before.hands} deg.`,
        `After  ('${al.current}', ${a.method ?? "chain_to_chain"}, ${a.bones ?? "all"}): absolute limb angle ${after.abs} deg, feet ${after.feet} cm, hands ${after.hands} deg.`,
        `Per limb after: ${JSON.stringify(after.absBy)}.`,
      ];
      if (better && al.spine_bent_deg > 8) lines.push(`<- The spine itself is bent by ${al.spine_bent_deg} deg to copy the other skeleton's back. Look at it from the side; bones='limbs' avoids this.`);
      if (better) {
        lines.push(`Kept '${al.current}' as the current ${side} retarget pose.`);
        return text(lines.join("\n"));
      }
      const back = await run("set_retarget_pose(P['rtg'], P['side'], P['name'])", { rtg: a.retargeter, side, name: al.previous });
      lines.push(`NOT better - restored '${al.previous}'${back.ok ? "" : ` (restore FAILED: current ${back.current})`}.`);
      return text(lines.join("\n"), !back.ok);
    },
  );

  server.tool(
    "pose_asset_create",
    "Create a Pose Asset from an AnimSequence (one pose per frame - bake/pose a short clip first) and optionally " +
      "rename its poses in order. Pose assets drive pose blending in Anim Blueprints and pose libraries.",
    {
      anim: z.string().describe("Source AnimSequence path (each frame becomes a pose)."),
      path: z.string().describe("New PoseAsset path; must not exist."),
      poseNames: z.array(z.string()).optional().describe("New names for poses 0..n-1 (extra poses keep Pose_N)."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await run("create_pose_asset(P['anim'], P['path'], P['names'])", { anim: a.anim, path: a.path, names: a.poseNames ?? null });
      if (!r.ok) return text(`Error: ${r.error ?? "no poses created"}`, true);
      return text(`Created ${r.pose_asset} with ${r.count} pose(s): ${r.poses.slice(0, 30).join(", ")}${r.count > 30 ? ", ..." : ""}` +
        (r.renamed.length ? `\nRenamed ${r.renamed.length}.` : ""));
    },
  );
}
