# Workspace archive

This directory organizes the project-level files from the `nuwa ios` workspace into the
device repository (`pubglite55/UniXNU-nuwa`, branch `a-track-ios18`) in reviewable batches.
The authoritative device source remains the repository root (`board.toml`, `patches/`,
`package/`, `scripts/`, `camera/`, etc.); `workspace/` is a versioned snapshot of the
workspace-level status, guides, references, helper scripts, and historical ports.

## Layout

- `status/` — current status and planning records (`NOTES.md`, `plan.md`, handoffs, worksheets).
- `guides/` — workspace README/AGENTS and legacy design notes (`legacy/`, Chinese filenames mapped to ASCII with a mapping table in `legacy/README.md`).
- `skills/` — workspace-local agent skills for nuwa CI verification and XNU driver pitfalls.
- `scripts/` — workspace-level helper scripts (USB preparation, payload/DTB inspection, WSL setup, etc.).
- `patches/` — workspace-level standalone patch (`0005-dpu-scaler.patch`).
- `refs/` — reference board configs, DTS/DTSI sources, and package definitions.
- `notes/` — historical work memory snapshots.
- `archive/ports/` — early `ports/UniXNU-nuwa` skeleton kept for historical reference.

## Not uploaded here

Large binaries and private/local material stay in the local workspace: `downloads/`
(IPSW, userdata, CI images, seeds), `.tmp/`, `.tools/`, `work/` clones, device logs,
credentials/tokens, and binary artifacts ignored by `.gitignore` (`.dtb`, `.img`, `.macho`,
`.adt`, etc.). The three pre-existing untracked Bluetooth baseline scripts in `scripts/`
remain untouched and uncommitted.
