# Known gap: level instances cannot be edited in place via MCP

<!-- CLAUDE-NOTE: Filed 2026-12-09 while building the stage-production tools. -->

## Symptom

`level_instances` can list and place level instances, but cannot enter an instance, change its contents and commit.
The edit / commit calls are not exposed to editor Python on UE 5.6.1 or 5.8.4.

## Workaround

Open the source level (`open_level`), edit and save it, then reopen the stage level. Every instance picks up the change.

## Suggested fix

A C++ route over the level instance subsystem's edit and commit functions, then `edit` / `commit` actions on the tool.

## Cost

Two level switches per edit, and the set piece is not seen in its stage context while editing.
