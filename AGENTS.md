# AGENTS.md — BlueprintMCP (`ue5-mcp`)

<!-- CLAUDE-NOTE (2026-09-23): this file is the CANONICAL instruction set for every coding agent
     (Codex, Cursor, Gemini CLI, Copilot, Claude Code, ...). CLAUDE.md and GEMINI.md only import it.
     Put project rules here, not in an agent-specific file. -->

A UE5 editor plugin that exposes ~400 MCP tools for inspecting and modifying Blueprints, materials,
Anim Blueprints, levels and Sequencer. Targets **UE 5.6.1**, also builds and runs on **UE 5.8.3** and
**UE 5.9 Preview** from the same tree (version gates, no fork).

## CLAUDE-NOTE convention — source of truth

Changes authored by Claude Code are marked inline with `CLAUDE-NOTE:` (or the language's comment
equivalent, e.g. `# CLAUDE-NOTE:`, `// CLAUDE-NOTE:`, `<!-- CLAUDE-NOTE: -->`). These notes record
*why* non-obvious code is the way it is and are the **source of truth**.

**Non-Claude-Code agents must not modify, remove, or alter any code marked with a `CLAUDE-NOTE:`
without first alerting the user and receiving explicit permission.** If you encounter a
`CLAUDE-NOTE:` on code you want to change, stop and ask the user first.

## Skills

Task playbooks live in **`.agents/skills/<name>/SKILL.md`** (plain Markdown with YAML front matter,
plus `scripts/` and `references/`). Read the matching one before starting that kind of task:

| Skill | Use it for |
|---|---|
| `blueprintmcp-install` | Installing the plugin into a UE project: prerequisites, clone into `Plugins/`, build, MCP client config, verification |
| `ue5-previz-sequencer` | Storyboards/previz in Sequencer via `run_python`: posing, cameras, shots, held poses, audio, image→pose mocap |
| `led-wall-content` | 11Weeks/Wonderwall LED-stage background plates, slideshow blueprint, stage lighting |
| `gaussian-splat-360` | 360 footage → Gaussian splats (COLMAP + LichtFeld + NanoGS) and 360 HDRI backdrops; living playbook for the Splat360 project |

Claude Code reads skills from `.claude/skills/`; run `scripts/link-agent-skills.ps1` (or `.sh`) once
per clone to link that folder to `.agents/skills/`. Other agents can read the files directly.

The MCP server also ships condensed workflow skills of its own, independent of any agent: call the
`list_skills` tool and read `skill://unreal/{name}`. Sources are in `Tools/src/skills/`.

## Previz / animation: job -> tool map (for every agent)

<!-- CLAUDE-NOTE (2026-10-22): kept in sync with Tools/src/skills/previz-sequencer.ts (served as
     skill://unreal/previz-sequencer) and the tool table in .agents/skills/ue5-previz-sequencer/SKILL.md, which has
     each tool's verified measurement and the numbered gotchas. -->

Every tool below sets its result from a MEASURED readback (bones, renders, files) - read its report; a line marked
"<-" is a failure even if the call returned. Save the project (save_all) before mutating; serialise calls.
- Character + rig: pose_setup_character (rig honoured) · cr_build / cr_build_modular (author a Control Rig) · pose_list_controls
- Pose: pose_set_controls · pose_read · pose_reach (hand/foot to a point) · pose_look_at · pose_hand / pose_palm ·
  pose_fk · pose_layer (additive over a clip) · pose_tween (breakdowns) · pose_mirror · pose_snap · pose_space_switch ·
  pose_constrain · pose_library_save / _apply · pose_asset / pose_asset_create · pose_statue (freeze a pose as a
  background figure) · pose_ground_check / pose_ground_fix · pose_set_interpolation (held keys)
- Props: prop_attach · prop_key · prop_socket · prop_check · seq_constrain (parent/look-at constraints, bake on remove)
- Animation clips: anim_walk · anim_stitch (join clips, root motion) · anim_edit · anim_bake · anim_fbx / skel_fbx ·
  anim_clip_info · anim_foot_report · pose_motion_report · take_record
- Anim Blueprints / blending: anim_bp_check · anim_bp_drive · add_anim_node · anim_node_measure · anim_transition_rule ·
  create_blend_space · blend_space_check · aim_offset_check · anim_montage · anim_dynamic_montage · set_blend_profile ·
  create_mirror_table · pose_search_build · rt_live
- Retarget / IK: ikrig_create · retarget_setup · retarget_align_pose (MetaHuman target: bones "limbs") · retarget_animations
  (clips or a whole folder; also checks the hands)
- Sequencer: seq_bind · seq_tracks (fade, marks, mute/lock, material keys) · seq_property · seq_curve ·
  seq_subsequence · seq_master (shots track + audio) · seq_light
- Camera / shot: shot_camera · shot_camera_follow · shot_rig (dolly/crane) · shot_camera_shake · shot_frame_check ·
  shot_sightlines (staging/occlusion) · shot_look (DoF on a subject, white balance, grading, vignette, bloom, fog) ·
  shot_light (key/fill/rim relative to the camera) · viewport_pilot · shot_capture
- Render: shot_render (MP4) · shot_stills (every camera at chosen frames) · shot_render_passes (lit/unlit/
  path_tracer/depth/normal/motion) · shot_object_ids · shot_render_graph (Movie Render Graph, clean plates)
Habits that the tools encode: scrub twice before reading bones (they refresh between calls); look at a render, not
only numbers; a camera added by Sequencer has focus/aperture TRACKS that override component edits; spawnable
templates ignore setter functions (write properties); keep test content in /Game/_MCPLab.

## Stage production: job -> tool map

Python-backed (no DLL rebuild), same on 5.6 and 5.8; they need a full editor, not the commandlet.
- Assets: asset_ops (info, move, duplicate, fix_redirectors) · validate_assets · get_mesh_report -> mesh_setup
- Levels: replace_actors (dryRun first) · data_layers (World Partition only) · level_instances
- Before a render or a handover: validate_sequence · perf_capture · validate_assets
- Perforce: source_control. It has no submit, discard or sync on purpose; leave those to a person.
Check out an asset AND everything that uses it before moving it: Unreal otherwise opens a blocking dialog, so
asset_ops refuses. Regression test: `Tools/test/manual/stagepack-e2e.mjs`, on a throwaway project only.

## Blueprint graphs as text

Reach for `read_graph_text` / `write_graph_text` before `add_node`, `connect_pins` or `build_graph`: one line per
node, the whole graph in one call, on 5.6 and 5.8 alike. Writing is all or nothing: it is compiled, and on any problem
undone and reported by line. `dryRun` does the same and always undoes. Variables and functions must exist first
(`add_variable`, `create_graph`). Use `mode: "replace"` only with text that was read with its `#ids`.
Not creatable from text (they can be wired and kept): timelines, collapsed graphs, anim nodes, Add Component.
Live regression test: `Tools/test/manual/graph-text-e2e.mjs` (undo history, open editors, Widget Blueprints).

## UI and audio: job -> tool map

- Widget layout: read_widget_text -> write_widget_text (one line per widget, indented = inside; all or nothing like
  graph text) before add_widget / set_widget_property · widget_animation (tracks and keys) ·
  widget_preview (a picture at any screen size and animation time, with positions and overflow flags; needs a full editor)
- Sound assets: audio_report (measured LUFS, peak, clipping, silence) -> audio_setup (class, submix, attenuation,
  looping..., or match loudness with targetLufs). Audio on a sequence is seq_audio.
- MetaSound: metasound_nodes (exact class and pin names) -> metasound_build (checks all, then renders and measures) ·
  metasound_read (the same JSON) · sound_render (WAV with chosen parameter values)
Function bindings of widgets are shown as `// notes` in the text and cannot be written with it.
Live regression tests: `Tools/test/manual/widget-text-e2e.mjs` and `audio-e2e.mjs`, on a throwaway project only.

## Game systems: job -> tool map

- AI: blackboard (keys) -> behavior_tree_nodes -> write_behavior_tree / read_behavior_tree (one line per node,
  decorators and services under their node; all or nothing, tried on a copy first)
- StateTree: state_tree_nodes -> write_state_tree / read_state_tree (states, `task`, `if`, `on Trigger -> Target`,
  bindings as `@Parameters.Name`; compiled on a copy before the asset is touched)
- Abilities (GAS): gameplay_tags (list, add, remove) -> gameplay_effect (duration, modifiers on attributes, tags)
- Input: input_setup (Enhanced Input actions and mapping contexts; Python-backed)
- UI data: widget_viewmodel (MVVM view models and bindings of a Widget Blueprint)
StateTree and widget_viewmodel need the OPTIONAL plugin in `GameSystemsExt/` (copy it to
`<Project>/Plugins/BlueprintMCPGameSystems`, build, restart); without it the tools say so. The rest is in the core plugin.
An input of a StateTree node (e.g. `Left` of CompareInt) must be bound, not typed in: the compiler refuses it otherwise.
Tests: `Tools/test/tools/game-systems.test.ts` and `state-tree.test.ts` (the second skips without the add-on).

## Content, settings and play-time checks: job -> tool map

- Getting files in: import_files (textures, sounds, meshes; dryRun first; refuses to overwrite without `replace`)
- Data: data_table (read; write merges rows, removes rows, creates the table when `rowStruct` is given) · edit_enum
  (`entries` is the whole list in order; an entry left out is removed only with `allowRemove`)
- Settings: project_settings (list -> read -> write; saved to the config file and read back; some need an editor restart)
- Physics: physics_asset (read; create fits bodies to a skeletal mesh; write changes bodies, shapes, constraint limits)
- AI navigation: nav_query (info, path, project, random, rebuild; `world: "game"` asks the running game)
- While the game runs (start_pie): pie_input (tap / hold / release an Enhanced Input action) · ability_inspect
  (abilities, attributes, active effects, tags of an actor; attributes exist only while the game runs)
import_files, data_table, nav_query and ability_inspect are Python-backed and need a full editor. A tap of pie_input
lasts one frame, so check its effect in the game; hold and release are read back from the game.
A second editor can serve on another port: start it with `-BlueprintMCPPort=9848` and set `UE_PORT=9848` for the server.
Tests: `Tools/test/tools/pack5.test.ts`; live `Tools/test/manual/pack5-e2e.mjs`, on a throwaway project only.

## Structs, pixels, abilities, cues and EQS: job -> tool map

- Structs: create_struct -> edit_struct (rename, reorder, defaults, tooltips; all checked first; no type changes)
- Textures: texture_pixels (values at points, min/max/mean of a region, PNG/EXR export; source image or render target)
- GAS: gameplay_tags -> gameplay_effect -> gameplay_ability (tags, cost, cooldown, policies; what it does is its graph:
  write_graph_text) -> gameplay_cue (notify for a GameplayCue.* tag; an effect triggers it with props GameplayCues)
- EQS: eqs nodes -> write (generator per line, `test` lines under it) -> read -> run (querier actor, editor or game)
A new EQS test filters AND scores with a 0-0 range: give TestPurpose=Score. Generators project onto the nav mesh unless
ProjectionData=(TraceMode=None). A write rebuilds the query's editor graph (node positions are lost).
Tests: `Tools/test/tools/pack6.test.ts`; live `Tools/test/manual/pack6-e2e.mjs`, on a throwaway project only.

## Engine upgrade, LED plates, curves, morphs and events: job -> tool map

- Moving a project to a new engine: upgrade_check (reads the CLOSED project and both installed engines from disk; no
  editor, changes nothing): missing, renamed or Fab-only plugins, prebuilt plugins, C++ to rebuild, assets that use them
- LED video plates: media_plate check (codec, size, frame rate, gaps, EXR compression, which codec plugin plays it) ->
  create (MS_ source + a Media Plate actor, or MP_/MT_ player and texture for a material) -> status (is it playing)
- Data: curve_table (read/write rows, each row its own key times) · morph_targets (list, rename, remove)
- Sequencer: seq_events (event keys calling a function on a bound actor, e.g. SetActorHiddenInGame; C++ names)
Python-backed (no C++), need a full editor. On 5.6, curve_table and morph rename/remove say they need 5.8 (5.6's Python
has no calls for them), and seq_events cannot read back an event's function name. A Media Plate is selected with
SelectMediaSourceAsset; writing its media_plate_resource reads back but plays nothing. Image sequences play at the
rate set on their source (24 unless set). Never ask SequencerTools for bound objects over an open range: it asserts.
Tests: `Tools/test/unit/pack7.test.ts`; live `Tools/test/manual/pack7-e2e.mjs` (UE_PORT must be set, not 9847).

## Looking at levels, long jobs, VR timing, MetaHumans and Fab: job -> tool map

<!-- CLAUDE-NOTE (2027-01-02): added while building a VR piece on UE 5.9; each came from something that went wrong there. -->

- Review a scene: view_stills (many viewpoints, any size, one contact sheet back). After building or changing a set, look at it
  from where the player stands, all round and close up, before calling it done. viewport_capture stays for one quick look.
- Work longer than run_python's 5 minutes (imports, bakes, batch edits, play-throughs): python_job. Write it as
  `def steps():` with a `yield "text"` after each item, so that the editor keeps answering and the job can be cancelled.
- Is it fast enough: level_timing (saved level, its own process, `stereo` for VR). Close the editor first. Compare GPU passes
  rather than totals when its report says something else was using the card.
- MetaHumans: metahuman status -> finish (rig, textures, build; a folder at a time). rig sends the face to Epic's servers:
  ask the user first, always for a real person's face.
- Assets the user owns on Fab: fab_library search -> install. It reports folders and size, and whether Git would pick them up.
All are TypeScript and Python, no C++. view_stills, python_job and metahuman need a full editor; fab_library needs UE 5.9 with Epic's
MCP server on; level_timing needs no editor. Run live on 5.9.0 only so far.
Tests: `Tools/test/unit/pack8.test.ts`; live `Tools/test/manual/pack8-e2e.mjs` (UE_PORT must be set, not 9847).

## Using the MCP server

- **Connecting a client:** see `docs/mcp-clients.md` (Claude Code, Claude Desktop, Cursor,
  VS Code/Copilot, Codex, Gemini CLI, Windsurf).
- **Serving modes:** the **editor subsystem** (preferred) auto-starts on port 9847 when the UE5 editor
  is open. The **standalone commandlet** spawns a headless `UnrealEditor-Cmd.exe` (2-4 GB RAM, ~60 s
  startup); call `shutdown_server` when done.

### Seeing the editor — turn on `vision_mode` first

> **CLAUDE-NOTE (2026-09-22):** call `vision_mode(enabled=true)` at the start of any session that changes
> the level, materials, sequences or actors. Every state-changing tool call (including `run_python`) then
> returns a fresh viewport frame inline, digest-suppressed when nothing changed. Do **not** call
> `capture_view` / `viewport_capture` / `take_screenshot` after every edit — those are for one-off or
> off-viewport looks. For Sequencer work, lock the viewport to the camera cut
> (`LevelSequenceEditorBlueprintLibrary.set_lock_camera_cut_to_viewport(True)`) so the frames show the shot.

### Two servers on UE 5.8 — which one to reach for

> **CLAUDE-NOTE (2026-09-22):** on 5.8 projects Epic's native MCP (`unreal-mcp`, HTTP :8000) usually runs
> beside this one (`blueprint-mcp`, :9847); both drive the same editor and see each other's changes
> (verified in MyLab_5_8). Route by task, don't pick one:
> - **This server:** previz/Sequencer via `run_python` + the `ue5-previz-sequencer` skill, anything needing
>   `run_python`, `snapshot_graph`/`diff_graph`/`restore_graph`, material expression editing, `vision_mode`,
>   headless/commandlet runs, and **everything on 5.6** (Epic's is 5.8-only).
> - **Epic's server:** breadth — GAS, StateTree, UMG, physics, textures/meshes, project tooling, plugin
>   scaffolding + Live Coding. (For Blueprint graphs, `read_graph_text`/`write_graph_text` here do the job of its `*_graph_dsl`.)
>   Address tools by dotted class path via `call_tool`; `describe_toolset` on a big set overflows — grep the
>   saved result. Its image tools return base64 JSON; use `vision_mode` here for eyes.
> Setup for a new 5.8 project: `blueprintmcp-install` skill, Step 6.

> **CLAUDE-NOTE (2026-11-12): Epic's tools through this server.** `epic_toolsets`, `epic_describe` and
> `epic_call` proxy Epic's server (default `http://127.0.0.1:8000/mcp`, override with `UE_EPIC_MCP_URL`), so
> its toolsets stay usable when the client's own `unreal-mcp` connection is down, which is common: a client
> started before the editor marks it failed. `epic_describe(toolset, tools=[...])` returns schemas for only
> the tools named, avoiding the overflow above. They are TypeScript-only (no C++ route) and work on any
> build of this server, but need a **5.8+ editor with Epic's server running**; Epic's plugin does not exist
> for 5.6, so in a 5.6-only session they return a clear "could not reach" error.

### Topic docs — read before working in these areas

> **CLAUDE-NOTE (2026-12-31, updated 2027-01-02): Fab library.** Use `fab_library` to find or install something the user owns on
> Fab (UE 5.9). `docs/fab-library-access.md` has what Epic's `FabToolset` underneath can and cannot do, and the sign-in step.

> **CLAUDE-NOTE (2026-08-04): LED wall background content.** If working on the 11Weeks project / Wonderwall LED stage backgrounds, read `docs/led-wall-background-content.md` first — it documents the stage pixel map, where the 21:9 / 4K background plates live, and how to import them (Virtual Textures, BC7, sharp-vs-standard model choice).

> **CLAUDE-NOTE (2026-08-25): Substance Painter round-trip.** For UE ⇄ Painter texturing work (mesh export, parametric weathering materials, MEL graph builds), read `docs/ue-painter-roundtrip.md` first — it records the material-slot export trap, the MEL one-shot-rebuild rule and its crash mode, and the coverage-growth slider math. The Painter side lives in `F:\__PROJECTS\Substance-Paint-MCP` (its own agent instructions + `docs/ue-painter-workflow.md`).

## Engine version

The plugin targets **UE 5.6.1**; the prebuilt binaries are 5.6/Win64. UE 5.8.3 is also built and
verified from the same tree.

> **CLAUDE-NOTE (2026-12-02): UE 5.9 Preview** (CL 60738873) builds from the same tree with one gate
> (`ALandscape::HasLayersContent`, deprecated from 5.8). Headless suite 808 passed / 72 skipped / 0 failed on 5.9;
> live in MyLab_5_9_Preview: 9847 bind, `vision_mode` frames, previz `selfcheck()`, and the `epic_*` bridge
> (112 Epic toolsets) all pass. Build host: `F:\.bpmcp-build-59\BuildHost59`. Stay one tree: do not fork per engine.

This used to be documented as "5.4+", which was aspirational rather than verified — nothing in the
repo has been built against 5.4 or 5.5 in a long time, and some engine APIs the plugin uses do not
exist that far back (for example the `TRACE_BEGIN_REGION` / `TRACE_END_REGION` macros land in 5.6).
Treat 5.6.1 as the floor.

Other 5.x versions may well compile, but if you build against one, expect to fix API drift yourself
and do not assume the test suite has covered it. The `.uplugin` deliberately declares no
`EngineVersion` field, so the editor will not refuse to load the plugin on a different engine — the
constraint is documentation, not enforcement.

## Missing functionality

<!-- CLAUDE-NOTE (2026-08-25): This section used to say "open a GitHub issue with gh issue create",
     but issues are DISABLED on hoodtronik/Unreal-MCP-Ultra — that command fails. Gaps are tracked
     in-repo instead. -->

If you are trying to accomplish a Blueprint task and none of the available tools support it,
**automatically record the gap in this repo**: write a `docs/KNOWN-ISSUE-<short-slug>.md` following the
pattern of the existing ones (symptom, workaround used, suggested fix, real cost), then commit and push
it. Do not ask the user to file it — write it yourself, then inform the user and point them at the doc.

Current open gaps live in `docs/KNOWN-ISSUE-*.md` (e.g. wildcard-pin propagation, Call-In-Editor flag on
custom events).

## Development

Instructions for modifying BlueprintMCP's own source. Paths below are relative to this repo; inside a
UE project the repo is `Plugins/BlueprintMCP/`.

### Project shape

- `Tools/` — TypeScript MCP server (stdio).
- `Source/BlueprintMCP/` — the compiled C++ UE5 **editor** plugin that does the actual work.
  TypeScript calls it over HTTP on `localhost:9847`.

```
Tools/src/index.ts + Tools/src/tools/*   (TypeScript MCP server)
    ↓ HTTP calls to localhost:9847
Source/BlueprintMCP/…                    (C++ HTTP backend inside UE5)
    ↓ UE5 engine APIs
.uasset files
```

The two halves are separate programs. A change to a tool's behaviour usually needs edits on both sides.

### Build requirements

**After ANY change to TypeScript or C++ files, you MUST build and verify before considering the work
done.** Do not ask the user to build — run the build commands yourself. Wait for the build to succeed
and fix any errors before moving on.

**Delegating to sub-agents:** if you hand code edits to sub-agents, you (the parent) still own the
build. Sub-agents usually cannot run UnrealBuildTool. After all of them finish: run `npm run build`
for TypeScript changes, run UnrealBuildTool for C++ changes, fix compile errors yourself, and only then
report completion. Do NOT say "C++ needs rebuild" or "build on next editor open" — run the build.

#### TypeScript

```bash
cd Tools
npm run build
```

Runs `tsc` and outputs to `dist/index.js`. The MCP server runs from `dist/`, not `src/` — changes to
`src/` have no effect until built. If the build fails with EPERM on dist files (Perforce read-only),
clear the attribute first: `attrib -R "Tools\dist\index.js"` (and `index.js.map`).

#### C++

Build from the UE project root:
```bash
"C:\Program Files\Epic Games\UE_5.6\Engine\Build\BatchFiles\Build.bat" <YourProject>Editor Win64 Development "<path\to\YourProject.uproject>" -waitmutex
```

Or open the `.sln` in Visual Studio and build **Development Editor | Win64**. If C++ source files are
read-only (Perforce), `attrib -R` them before editing.

### Coding patterns: C++ handlers

Follow the existing pattern exactly:
- Parse JSON body with `ParseBodyJson()` or read query params
- Validate required fields, return `MakeErrorJson()` on failure
- Load blueprint with `LoadBlueprintByName()` (handles both regular BPs and level blueprints)
- Use SEH wrappers (`TryCompileBlueprintSEH`, `TrySavePackageSEH`) for crash safety on Windows
- Save with `SaveBlueprintPackage()` (handles compilation, map packages, and read-only files)
- Return JSON via `JsonToString()` with consistent field naming
- Log with `UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: ..."))`

### Coding patterns: TypeScript tools

- Call `ensureUE()` first to guarantee the backend is running
- Use `ueGet()` for read-only endpoints, `uePost()` for mutations
- Format responses as human-readable text (not raw JSON)
- Include `nextSteps` hints for mutation tools
- Support `dryRun` parameter on mutation tools where applicable

### Adding a tool — both sides required

1. **C++**: implement `HandleX` in a `BlueprintMCPHandlers_*.cpp`, declare it in
   `BlueprintMCPServer.h`, **bind the route** in `Start()`, and **add the dispatch entry** in
   `RegisterHandlers()`.
2. **TypeScript**: add the `server.tool(...)` definition in `Tools/src/tools/` (Zod schema, HTTP call,
   response formatting).
3. **Tests (required)**: add integration tests in `Tools/test/tools/` covering the success case, error
   cases (missing fields, non-existent BP) and response fields.
4. **Build and verify**: `npm run build`, rebuild C++, `npm test`.

**Step 1's last two items are the ones people forget.** A handler that is implemented and declared
but never routed produces a tool that is advertised to the agent and 404s when called. As of
2026-07-22 there were ~78 such orphan handlers in this repo (`spawn_actor`, `undo`/`redo`, viewport,
cvars, widgets, PIE runtime, and more). Check for an existing handler before writing a new one.

### Testing

The test suite is self-bootstrapping: it generates a temporary UE5 project, spawns a headless
commandlet, creates Blueprint fixtures via the API, runs tests, and cleans up. No committed `.uasset`
files are needed.

```bash
cd Tools
npm test              # full suite (requires UE 5.6.1 installed)
npm run test:watch    # re-run on change
npx tsc --noEmit      # type check only, no UE needed
```

Writing tests: copy the structure of any `Tools/test/tools/*.test.ts` — a `describe` block that creates
its fixture with `createTestBlueprint` in `beforeAll`, deletes it with `deleteTestBlueprint` in
`afterAll`, and covers success, a non-existent blueprint, and missing required fields.
- Use `uniqueName()` for fixture names to avoid collisions
- Use `.js` extensions in imports (Node16 ESM resolution)
- Test the HTTP API directly (`ueGet`/`uePost`), not the MCP tool layer
- The test commandlet runs on port 19847 (not 9847) to avoid conflicts with a running editor

### Gotchas worth knowing before you debug something for an hour

- **`npx tsc --noEmit` does not typecheck tests.** `tsconfig.json` is `include: ['src/**/*']`. Test
  and harness code is validated only by actually running Vitest.
- **The test suite baseline is not zero failures.** As of 2026-07-22: 41 files / 402 tests pass, 18
  files / 110 tests fail. Nearly all failures are the orphan-handler problem above, plus one
  test-side bug (`batch-set-pin-default` reads `pin.default`; the C++ emits `defaultValue`).
  **Compare against this baseline before blaming your change.**
- **`SaveBlueprintPackage` compiles the Blueprint as part of saving.** Do not add a separate compile
  step around it, and be aware that per-node saving is the dominant cost in batch operations.
- **New routes need a full editor restart.** Live Coding does not re-run `Start()` /
  `RegisterHandlers()`. New TS tools need an MCP client reconnect to appear.
- **Author-written tests confirm the author's model, not reality.** For engine-facing work, drive it
  in a live editor (`localhost:9847` with the editor open) before trusting green tests.
