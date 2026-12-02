// tg aio — the all-in-one Mac/PC app for the goggles.
//
// It IS eyepiece-pc, with a one-command desktop launch: start the native
// binary (vendored at host/eyepiece-pc, or an installed Eyepiece.app) and open
// its own web UI in a Chromium --app window so the whole thing reads as a
// single native app. No second server, no second window for the default case.
//
//   send (PC → goggles):      eyepiece-pc's web UI (axum, 127.0.0.1:4174)
//   receive (goggles → PC):   `tg screencast`, or `tg aio --recv` for a second
//                             Chromium window on the tinkerglass screencast page
//
// We DON'T pass --open-web to eyepiece-pc: that opens the user's default
// browser as a normal tab (no --app window). We open Chrome ourselves.
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { existsSync, mkdirSync } from "node:fs";
import { createConnection } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { ROOT, register, type Args, type Out } from "./registry.ts";

const EYEPIECE_SUBMODULE = join(ROOT, "host/eyepiece-pc");
const EYEPIECE_WEB_BUILD = join(EYEPIECE_SUBMODULE, "web/build");
const EYEPIECE_PORT = 4174;   // eyepiece-pc's default

interface ChromiumPath { name: string; bin: string }

function chromiumCandidates(hint?: string): ChromiumPath[] {
  const out: ChromiumPath[] = [];
  if (hint) out.push({ name: hint, bin: hint });
  if (process.platform === "darwin") {
    out.push(
      { name: "Google Chrome", bin: "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" },
      { name: "Microsoft Edge", bin: "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge" },
      { name: "Brave Browser", bin: "/Applications/Brave Browser.app/Contents/MacOS/Brave Browser" },
      { name: "Arc", bin: "/Applications/Arc.app/Contents/MacOS/Arc" },
      { name: "Chromium", bin: "/Applications/Chromium.app/Contents/MacOS/Chromium" },
    );
  } else if (process.platform === "win32") {
    const pf = process.env["ProgramFiles"] ?? "C:/Program Files";
    const pf86 = process.env["ProgramFiles(x86)"] ?? "C:/Program Files (x86)";
    out.push(
      { name: "Google Chrome", bin: `${pf}/Google/Chrome/Application/chrome.exe` },
      { name: "Google Chrome (x86)", bin: `${pf86}/Google/Chrome/Application/chrome.exe` },
      { name: "Microsoft Edge", bin: `${pf}/Microsoft/Edge/Application/msedge.exe` },
      { name: "Microsoft Edge (x86)", bin: `${pf86}/Microsoft/Edge/Application/msedge.exe` },
    );
  } else {
    for (const n of ["google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "microsoft-edge", "brave-browser"])
      out.push({ name: n, bin: n });
  }
  return out;
}

function pickChromium(hint?: string): ChromiumPath | null {
  for (const c of chromiumCandidates(hint)) {
    if (c.bin.includes("/") || c.bin.includes("\\")) {
      if (existsSync(c.bin)) return c;
    } else {
      try { execFileSync("which", [c.bin], { stdio: "ignore" }); return c; } catch { /* keep looking */ }
    }
  }
  return null;
}

function openAppWindow(ch: ChromiumPath, url: string, profileName: string): void {
  const profile = join(tmpdir(), `tg-aio-${profileName}`);
  mkdirSync(profile, { recursive: true });
  const args = [
    `--app=${url}`,
    `--user-data-dir=${profile}`,
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-features=TranslateUI",
  ];
  const child = spawn(ch.bin, args, { stdio: "ignore", detached: true });
  child.unref();
}

/** Find an eyepiece-pc binary. Prefer the submodule build, then the installed
 *  Eyepiece.app on macOS, then $PATH. */
function findEyepiecePc(hint?: string): string | null {
  const cands: string[] = [];
  if (hint) cands.push(hint);
  cands.push(join(ROOT, "host/eyepiece-pc/target/release/eyepiece-pc"));
  cands.push(join(ROOT, "host/eyepiece-pc/target/debug/eyepiece-pc"));
  if (process.platform === "darwin") cands.push("/Applications/Eyepiece.app/Contents/MacOS/eyepiece-pc");
  for (const p of cands) if (existsSync(p)) return p;
  try { return execFileSync("which", ["eyepiece-pc"]).toString().trim() || null; } catch { return null; }
}

async function waitForPort(port: number, host: string, timeoutMs: number): Promise<boolean> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const ok = await new Promise<boolean>((res) => {
      const s = createConnection({ host, port });
      s.once("connect", () => { s.destroy(); res(true); });
      s.once("error", () => { s.destroy(); res(false); });
    });
    if (ok) return true;
    await new Promise((r) => setTimeout(r, 200));
  }
  return false;
}

register("aio", {
  summary: "open the all-in-one app (eyepiece-pc + a Receive tab on this tree's web UI)",
  usage: "tg aio [--eyepiece=path] [--browser=path] [--no-open] [--stock-ui]",
  run: async (a: Args, out: Out) => {
    const browserHint = flagStr(a, "browser");
    const noOpen = a.flags.has("no-open");
    const stockUi = a.flags.has("stock-ui");

    const bin = findEyepiecePc(flagStr(a, "eyepiece"));
    if (!bin) {
      out(
        "eyepiece-pc isn't built or installed.\n" +
          "  • build from the vendored submodule: cd host/eyepiece-pc && cargo build --release\n" +
          "    (needs ffmpeg libraries; on macOS: brew install ffmpeg)\n" +
          "  • or install from https://github.com/tinkerglass-org/eyepiece-pc/releases\n" +
          "  • or pass --eyepiece=<path> to point at a binary.",
      );
      return 1;
    }

    // Serve the submodule's web/ build (with our Receive tab added) when it
    // exists; --stock-ui forces the binary's bundled UI instead.
    const env: NodeJS.ProcessEnv = { ...process.env };
    if (!stockUi) {
      if (!existsSync(EYEPIECE_WEB_BUILD)) {
        out(
          `the vendored eyepiece-pc web UI isn't built yet.\n` +
            `  cd host/eyepiece-pc/web && pnpm install && pnpm build\n` +
            `(or pass --stock-ui to use the binary's built-in UI without the Receive tab)`,
        );
        return 1;
      }
      env["EYEPIECE_WEB_DIR"] = EYEPIECE_WEB_BUILD;
      out(`using the vendored web UI (${EYEPIECE_WEB_BUILD.replace(ROOT, ".")})`);
    }

    out(`starting eyepiece-pc (${bin.replace(ROOT, ".")})…`);
    const eyepiece: ChildProcess = spawn(bin, [], {
      stdio: ["ignore", "inherit", "inherit"],
      detached: false,
      env,
    });
    eyepiece.on("exit", (code) => out(`eyepiece-pc exited (${code})`));

    const ready = await waitForPort(EYEPIECE_PORT, "127.0.0.1", 15000);
    if (!ready) {
      out("eyepiece-pc's web UI didn't come up on 127.0.0.1:4174 within 15s.");
      try { eyepiece.kill("SIGTERM"); } catch { /* */ }
      return 1;
    }

    const url = `http://127.0.0.1:${EYEPIECE_PORT}/`;
    if (!noOpen) {
      const ch = pickChromium(browserHint);
      if (!ch) {
        out(`no Chromium-based browser found. Open ${url} yourself; eyepiece-pc is running.`, { ok: true, url });
      } else {
        out(`opening eyepiece-pc in ${ch.name}…`, { ok: true, url, browser: ch.name });
        try { openAppWindow(ch, url, "aio"); }
        catch (e) { out(`couldn't open ${ch.name}: ${(e as Error).message}. Open ${url} by hand.`); }
      }
    } else {
      out(`eyepiece-pc ready at ${url}`, { ok: true, url });
    }

    return await new Promise<number>((res) => {
      eyepiece.on("exit", (code) => res(code ?? 0));
      process.on("SIGINT", () => { try { eyepiece.kill("SIGTERM"); } catch { /* */ } });
      process.on("SIGTERM", () => { try { eyepiece.kill("SIGTERM"); } catch { /* */ } });
    });
  },
});

const flagStr = (a: Args, k: string) => (typeof a.flags.get(k) === "string" ? String(a.flags.get(k)) : undefined);
