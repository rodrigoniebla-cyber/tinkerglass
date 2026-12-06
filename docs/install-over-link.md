# install-on-device: `LinkGogglesDevice` adapter

Design note for the H follow-up listed in [resume-plan.md](resume-plan.md#h-getting-the-marketplace-bundle-onto-the-goggles--option-2-shipped-install-on-device-is-the-follow-up). The browser's **Install** button currently downloads and verifies a bundle, but can't actually run [install.ts](../host/core/src/install.ts)'s install pipeline because `install()` wants a `Device` and the browser only has a `Goggles` (specifically, `LinkGoggles`).

## The two interfaces

```ts
// device.ts
interface Device {
  readonly label: string;
  sh(cmd: string): Promise<ShellResult>;       // root shell, never throws on non-zero
  push(path: string, data: Uint8Array, mode?: number): Promise<void>;
  pull(path: string): Promise<Uint8Array>;
  reconnect?(): Promise<void>;
}

// goggles.ts
interface Goggles {
  readonly via: "link" | "adb";
  status(): Promise<TgdStatus | null>;
  getConfig/setConfig/readFile/writeFile/removeFile/tail/log/systemInfo
}
```

`writeFile` + `readFile` + `removeFile` map cleanly to `push` / `pull` / `rm`. The gap is `sh()` — `Goggles` has no "run a shell command" capability.

## Options

### 1. Synthesize `sh()` from `writeFile` + a script-runner RPC (recommended first)

`writeFile` a short script to a scratch path under `TG_PATH_STAGE`, add a minimal `exec` RPC to the control link that runs `/system/bin/sh <path>` under core.link's domain, capture stdout+stderr+exit, delete the script. One new RPC, no new concepts for `install()`.

Cost: one extra proto request/response (`Exec { path } -> Execed { out, code }`), one `do_exec` handler in `device/core/link/link.c`, one method on `ControlLink`, one TS wrapper.

Risk: `core.link`'s SELinux domain. install.ts calls lots of commands (`tgd commit`, `remount`, `mkdir`, `pidof`, ...). If any of them is outside core.link's domain's allowed transitions, the exec fails. The `do_install` work in `F` already proved `/system/bin/tgd` exec runs cleanly under core.link's domain, so the generic path is at least worth a try.

### 2. Compose each `install()` shell call out of existing RPCs

install.ts uses a finite set of shell patterns: `tgd <subcmd>`, `test -f`, `cat`, `mkdir -p`, `rm -rf`, `pidof natartos`, `remount /vendor ro`, etc. Each could be translated into either a dedicated RPC (`tgd_subcmd`, `exists`, `rmdir`, ...) or fused into fewer RPCs (`Tgd { subcmd, args }` as a single call).

Cost: much larger. ~15-20 call sites in install.ts, plus `legacy.ts`, plus the `maybeEnterUsbMode` path.

Only pick this if option 1 hits a SELinux wall.

### 3. Hoist install.ts above `Device`

Refactor `install()` to take a smaller injected capability set instead of `Device`. install.ts has 500+ lines of shell calls — this is where the doc says "install() is shell-heavy." Big refactor, hard to test incrementally. Last resort.

## Recommended plan

1. Add `Exec` to [contract/tinkerglass-control.proto](../contract/tinkerglass-control.proto); copy to `host/eyepiece-pc/contract/`; `./tg dev proto`.
2. Device-side `do_exec` in `device/core/link/link.c`:
   - `exec_path` validated inside `TG_PATH_STAGE` (same check pattern as `do_install`).
   - Must exist, must be a regular file, must be executable.
   - `run_capture("/system/bin/sh", exec_path)` with the same 120 s guard `do_install` uses.
   - Returns `Execed { out, code }`.
   - Host test alongside the `do_install` test, under `device/core/link/test/`.
3. `ControlLink::exec(path) -> ExecResult` in [host/eyepiece-pc/crates/eyepiece-link/src/link.rs](../host/eyepiece-pc/crates/eyepiece-link/src/link.rs).
4. `host/core/src/exec-over-link.ts` — a `LinkGogglesDevice implements Device` adapter:
   - `label`: `` `link ${LinkGoggles.systemInfo.serial}` ``
   - `sh(cmd)`: write cmd to `${STAGE}/sh-${nonce}.sh`, call `link.exec`, remove file, return `{ out, code }`.
   - `push(path, data, mode)`: `LinkGoggles.writeFile(path, data)`; mode handled via a chmod shell call if given.
   - `pull(path)`: `LinkGoggles.readFile(path)` with null → throw.
5. Wire into [host/eyepiece-pc/web](../host/eyepiece-pc/web) marketplace page: when the **Install** button has the staged bytes + sha256, construct `LinkGogglesDevice` and call `install(dev, bundle, { mods, bootStart: false }, { ... })`.
6. Status text updates on every install step; cancel path on page close.

## DoD for the H follow-up

- Proto + device + Rust + TS layers all round-trip `Exec` with a simple test program (e.g. `echo hi`).
- Host test for `do_exec` covers the path-validation cases (no `..`, must be in stage dir, must be executable).
- Install button installs `mods/dronecast/` (an experimental mod) end-to-end on a dev machine with the goggles link, then the install command reports `installed: true` and the goggles' `status` shows the mod.
- `pnpm typecheck`, `pnpm test`, `svelte-check`, service-worker `tsc`, `./tg dev build`, `cargo check -p eyepiece-pc` all green.

## Blocked on

The user's working tree has a partial `SessionManager` extraction from `rpc.rs::run_worker` that doesn't compile. Starting H on top would compound the mess — resolve the refactor first (either commit it finished or stash / revert the fragment), then begin H from a clean state.
