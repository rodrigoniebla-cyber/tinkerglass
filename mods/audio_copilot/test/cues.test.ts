// Audio Co-pilot's pure half: the OSD token rules (facts.c), the cue engine (cues.c) and the
// earcons and queue (palette.c), driven through test/cues_driver.c; plus the manifest.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { hostC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("audio-copilot-");
const BIN = join(TMP, "cues");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "cues_driver.c"),
    resolve(HERE, "../osc.c"), resolve(HERE, "../facts.c"), resolve(HERE, "../cues.c"), resolve(HERE, "../palette.c"), "-lm"]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** Run commands (tab-separated fields); returns the answer lines of each. */
function run(...cmds: string[][]): string[][] {
  const out = execFileSync(BIN, { input: cmds.map((c) => c.join("\t")).join("\n") + "\n" }).toString();
  return out.split("--\n").slice(0, -1).map((b) => b.split("\n").filter(Boolean));
}

/* ---- manifest ------------------------------------------------------------------------- */

const MANIFEST = JSON.parse(readFileSync(resolve(HERE, "../mod.json"), "utf8"));
const manifest = validateManifest(MANIFEST);

test("manifest: one preload, no bins or menu, the defaults the README promises", () => {
  assert.equal(manifest.id, "audio_copilot");
  assert.equal(manifest.build?.bins, undefined);
  assert.equal(manifest.menu, undefined);
  assert.deepEqual(manifest.build?.preload?.src, ["preload.c", "osc.c", "facts.c", "cues.c", "palette.c"]);
  assert.deepEqual(manifest.build?.preload?.libs, ["m"]);
  for (const f of ["preload.c", "osc.c", "facts.c", "cues.c", "palette.c"]) assert.ok(readFileSync(resolve(HERE, "..", f)).length > 0, f);
  const raw = MANIFEST as { platforms: unknown; maturity: unknown; default: unknown; config: Record<string, { default: unknown; options?: string[]; min?: number; max?: number }> };
  assert.deepEqual(raw.platforms, { zv902: "1.0.1600" });
  assert.equal(raw.maturity, "alpha");
  assert.equal(raw.default, false);
  const cfg = raw.config;
  const defaults = Object.fromEntries(Object.entries(cfg).map(([k, f]) => [k, f.default]));
  assert.deepEqual(defaults, {
    enabled: true, mode_acrobatic: true, mode_angle: true, mode_horizon: false, mode_turtle: true,
    armed_cues: true, home_lock: true, home_duplicate_s: 30, quiet_s: 2, queue_policy: "Skip",
    verify_polls: 2, volume: 9,
  });
  assert.deepEqual(cfg.queue_policy.options, ["Skip", "Replace", "Queue"]);
  assert.equal(cfg.volume.min, 2);
  assert.equal(cfg.volume.max, 18);
  assert.equal(cfg.home_duplicate_s.min, 0);
  assert.equal(cfg.home_duplicate_s.max, 300);
});

/* ---- facts ---------------------------------------------------------------------------- */

type Facts = { any: number; armed: number; modes: number; rescue: number; failsafe: number; link: number; home: number; overlay: number };
const EMPTY: Facts = { any: 0, armed: -1, modes: 0, rescue: 0, failsafe: 0, link: 0, home: 0, overlay: 0 };
const parseFacts = (line: string): Facts => ({
  any: Number(line.match(/any=(\d+)/)![1]), armed: Number(line.match(/armed=(-?\d+)/)![1]),
  modes: parseInt(line.match(/modes=([0-9a-f]+)/)![1], 16), rescue: Number(line.match(/rescue=(\d+)/)![1]),
  failsafe: Number(line.match(/failsafe=(\d+)/)![1]), link: Number(line.match(/link=(\d+)/)![1]),
  home: Number(line.match(/home=(\d+)/)![1]), overlay: Number(line.match(/overlay=(\d+)/)![1]),
});
const fact = (text: string, row = 0): Facts =>
  parseFacts(run(["facts", "16", "30", `${row}:${text}`])[0][0]);
const only = (patch: Partial<Facts>): Facts => ({ ...EMPTY, any: 1, ...patch });

test("facts: flight modes match their exact FC tokens", () => {
  const MODES: [string, number][] = [["ACRO", 1], ["AIR ", 1], ["ANGL", 2], ["HOR ", 4], ["TURT", 8]];
  for (const [tok, bit] of MODES) assert.deepEqual(fact(tok), only({ modes: bit }), JSON.stringify(tok));
  // the row is padded with spaces, so a token that ends a row is the space-terminated token too
  for (const tok of ["ANGLE", "ANGH", "ANG", "HORIZON", "ACROBATIC", "TUR", "AIRTIME", "TURTLE"])
    assert.equal(fact(tok).modes, 0, tok);
  // a token may sit against non-letters (spaces, brackets) and is case-insensitive
  assert.equal(fact(" N ANGL ").modes, 2);
  assert.equal(fact("angl").modes, 2);
  // several mode tokens in one grid OR together
  const two = parseFacts(run(["facts", "16", "30", "3:ANGL", "5:ACRO"])[0][0]);
  assert.equal(two.modes, 3);
});

test("facts: 'ANGLE' (Betaflight's arming-disabled reason) and RESCUE warnings never pass for modes", () => {
  for (const t of ["ANGLE", "DISARMED ANGLE", "ANGLE;", "ANGLE,", "ANGLE "]) assert.equal(fact(t).modes, 0, t);
  for (const t of ["RESCUE FAIL", "RESCUE N/A", "RESCUE OFF", "POSHOLD FAIL"]) assert.equal(fact(t).rescue, 0, t);
  assert.equal(fact("RESCUEX").rescue, 0);
});

test("facts: rescue / RTH tokens (Betaflight GPS rescue and INAV RTH)", () => {
  for (const t of ["RESC", "N-RESC", "RTH ", "WRTH", "(RTH)", "STARTING RTH", "CANCEL WP TO EXIT RTH", "RTH BACK TRACKING"])
    assert.deepEqual(fact(t), only({ rescue: 1 }), t);
  for (const t of ["PATH", "WRTHX", "EN ROUTE TO HOME", "EARTH", "RTHX"]) assert.equal(fact(t).rescue, 0, t);
  // WRTH is INAV's RTH: the letter before RTH must not hide it, and the space token still matches
  assert.equal(fact("WRTH ").rescue, 1);
});

test("facts: failsafe and link-lost tokens", () => {
  for (const t of ["!FS!", "FAILSAFE", "FAIL SAFE"]) assert.deepEqual(fact(t), only({ failsafe: 1 }), t);
  for (const t of ["RXLOSS", "BADRX", "RC RX LINK LOST", "NO RC LINK", "!RC RX LINK LOST!"]) assert.deepEqual(fact(t), only({ link: 1 }), t);
  for (const t of ["FS", "FAIL", "SAFE", "LINK", "RSSI LOW", "LINK QUALITY", "RSNR LOW"]) assert.equal(fact(t).failsafe + fact(t).link, 0, t);
});

test("facts: home point locked is the home symbol 0x11 directly followed by a digit on the same row", () => {
  assert.deepEqual(fact("\x11" + "123M"), only({ home: 1 }));
  assert.deepEqual(fact(" \x11" + "12"), only({ home: 1 }));
  assert.deepEqual(fact("\x11" + "0"), only({ home: 1 }));
  // no fix: the symbol then the dash; spaces in between; the symbol alone (nav map); a number elsewhere
  assert.equal(fact("\x11-").home, 0);
  assert.equal(fact("\x11 123M").home, 0);
  assert.equal(fact("\x11").home, 0);
  assert.equal(fact("123M").home, 0);
  // same row only: 0x11 ending a row, digits starting the next
  const end = " ".repeat(29) + "\x11";
  const [split, endOnly] = run(["facts", "16", "30", "0:" + end, "1:123"], ["facts", "16", "30", "0:" + end]).map((r) => r[0]);
  assert.equal(parseFacts(split).home, 0);
  assert.equal(parseFacts(endOnly).home, 0);
});

test("facts: armed is tri-state; nothing continuous is a fact", () => {
  assert.deepEqual(fact("ACRO"), only({ modes: 1 }));
  assert.deepEqual(fact("ARMED"), only({ armed: 1, overlay: 1 }));   // BF splash: ARMED alone
  assert.deepEqual(fact("DISARMED"), only({ armed: 0 }));
  assert.deepEqual(fact("READY"), only({ armed: 0 }));
  assert.deepEqual(fact("ARM IN 5.0"), only({ armed: 0 }));
  assert.deepEqual(fact("CRASHFLIP SW"), only({ armed: 0 }));
  assert.equal(fact("ARMED", 4).armed, 1);
  // the normal OSD with ARMED is not an overlay; DISARMED beside a mode is not either
  const [withMode, disarmedMode] = run(["facts", "16", "30", "0:ACRO", "1:ARMED"], ["facts", "16", "30", "0:ACRO", "1:DISARMED"]).map((r) => r[0]);
  assert.equal(withMode, "any=1 armed=1 modes=1 rescue=0 failsafe=0 link=0 home=0 overlay=0");
  assert.equal(disarmedMode, "any=1 armed=0 modes=1 rescue=0 failsafe=0 link=0 home=0 overlay=0");
  assert.equal(fact("DISARM IN 3").armed, -1);   // "ARM IN" inside a longer word
  assert.equal(fact("ARMING").armed, -1);
  // voltage, battery, RSSI, altitude, timers, current: no cue, ever
  for (const t of ["3.42V", "LOW BATTERY", "RSSI LOW", "BATTERY 3.3V 12.1A", "ALT 120M", "AIRTIME 01:23", "OVER CAP", "CPU OVERLOAD"])
    assert.deepEqual(fact(t), EMPTY, t);
  assert.deepEqual(fact(""), EMPTY);
});

test("facts: transient screens are overlays and report only armed", () => {
  for (const t of ["--- STATS ---", "*** STATS   1/2 -> ***", "DISARMED BY : FAILSAFE"])
    assert.deepEqual(fact(t), only({ armed: 0, overlay: 1 }), t);
  for (const t of ["! ARMED !", "<name>: ! ARMED !"]) assert.deepEqual(fact(t), only({ armed: 1, overlay: 1 }), t);
  const [a, b] = run(["facts", "16", "30", "0:INAV VERSION: 9.1.0", "1:ARMED"], ["facts", "16", "30", "0:!NO HOME POSITION!", "1:ARMED"]).map((r) => r[0]);
  assert.equal(a, "any=1 armed=1 modes=0 rescue=0 failsafe=0 link=0 home=0 overlay=1");
  assert.equal(b, "any=1 armed=1 modes=0 rescue=0 failsafe=0 link=0 home=0 overlay=1");
});

/* ---- engine --------------------------------------------------------------------------- */

const ACRO = "0:ACRO";
const ANGL = "0:ANGL";
const DIS = "1:DISARMED";
const ARM = "1:ARMED";

/** Settings line: mode mask, quiet gap (s), verify polls, queue policy (0 Replace, 1 Queue, 2 Skip), home lock. */
const SET = (mask = "f", quiet = "0", polls = "1", policy = "2", homeLock = "1", dupS = "30") =>
  ["mode", mask, quiet, polls, policy, homeLock, "1", dupS];
const evalAt = (ms: number, ...rows: string[]) => ["eval", "16", "30", String(ms), ...rows];
/** A fresh engine under the given settings, then the steps; one answer block per step. */
const session = (settings: string[], ...steps: string[][]): string[][] => run(settings, ["seed"], ...steps).slice(2);

test("engine: the first frame only seeds; a steady grid never repeats", () => {
  const ans = session(SET(), evalAt(0, ACRO, DIS), evalAt(100, ACRO, DIS), evalAt(200, ACRO, DIS));
  assert.deepEqual(ans, [[], [], []]);
});

test("engine: a changed reading must hold for verify_polls polls", () => {
  const ans = session(SET("f", "0", "2"), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, DIS),   // 1st poll: candidate
    evalAt(200, ANGL, DIS),   // a glitch frame resets the candidate
    evalAt(300, ACRO, DIS),   // 1st poll again
    evalAt(400, ACRO, DIS));  // 2nd poll: commits
  assert.deepEqual(ans[1], []);
  assert.deepEqual(ans[2], []);
  assert.deepEqual(ans[3], []);
  assert.deepEqual(ans[4], ["mode enter ACRO", "mode exit ANGLE"]);
});

test("engine: mode_mask filters watched modes; only watched edges cue, in mode order", () => {
  // watch ACRO only: ANGLE -> HORIZON emits nothing
  const noWatch = session(SET("1"), evalAt(0, ANGL, DIS), evalAt(100, "0:HOR ", DIS));
  assert.deepEqual(noWatch[1], []);
  // HORIZON off, ACRO + ANGLE + TURTLE on
  const ans = session(SET("b"), evalAt(0, "0:HOR ", DIS),
    evalAt(100, ACRO, DIS),
    evalAt(200, "0:TURT", DIS),
    evalAt(300, ACRO, DIS),
    evalAt(400, DIS));
  assert.deepEqual(ans[1], ["mode enter ACRO"]);
  assert.deepEqual(ans[2], ["mode exit ACRO", "mode enter TURTLE"]);
  assert.deepEqual(ans[3], ["mode enter ACRO", "mode exit TURTLE"]);
  assert.deepEqual(ans[4], ["mode exit ACRO"]);
});

test("engine: quiet gap drops non-urgent cues; failsafe and link loss ignore it", () => {
  const ans = session(SET("f", "3"), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, DIS),               // cues (no earlier cue)
    evalAt(1100, ANGL, DIS),              // inside 3 s: dropped
    evalAt(2100, "0:HOR ", DIS),          // inside 3 s: dropped
    evalAt(5000, ACRO, DIS),              // gap open since 100 ms: cues
    evalAt(5100, "0:!FS!", DIS),          // urgent inside the gap: cues (the mode exit is dropped)
    evalAt(5200, DIS),                    // failsafe gone; the exit was already taken
    evalAt(5300, "1:RXLOSS", "2:DISARMED")); // link lost inside the gap: cues
  assert.deepEqual(ans[1], ["mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(ans[2], []);
  assert.deepEqual(ans[3], []);
  assert.deepEqual(ans[4], ["mode enter ACRO", "mode exit HORIZON"]);
  assert.deepEqual(ans[5], ["failsafe !"]);
  assert.deepEqual(ans[6], []);
  assert.deepEqual(ans[7], ["link lost !"]);
});

test("engine: armed/disarmed cue once per committed flip; a disarm by failsafe is the failsafe cue only", () => {
  const ans = session(SET(), evalAt(0, ACRO, DIS),
    evalAt(100, ACRO, ARM),
    evalAt(200, ACRO, ARM),
    evalAt(300, ACRO, DIS),
    evalAt(400, ACRO, ARM),
    evalAt(500, "0:ACRO", "1:!FS!", "3:DISARMED"),    // failsafe + disarmed at once: only failsafe
    evalAt(600, "0:ACRO", "3:DISARMED"),              // failsafe clears
    evalAt(700, ACRO, ARM),
    evalAt(800, "0:ACRO", "1:RXLOSS", "3:DISARMED")); // link lost + disarmed: only link lost
  assert.deepEqual(ans[1], ["armed"]);
  assert.deepEqual(ans[2], []);
  assert.deepEqual(ans[3], ["disarmed"]);
  assert.deepEqual(ans[4], ["armed"]);
  assert.deepEqual(ans[5], ["failsafe !"]);
  assert.deepEqual(ans[6], []);
  assert.deepEqual(ans[7], ["armed"]);
  assert.deepEqual(ans[8], ["link lost !"]);
});

test("engine: armed is tri-state: UNKNOWN holds, the first known value after reset is adopted silently", () => {
  const ans = session(SET(), evalAt(0, ACRO),          // seed UNKNOWN
    evalAt(100, ACRO, DIS),          // first known: adopted, no cue
    evalAt(200, ACRO),               // UNKNOWN holds: still disarmed
    evalAt(300, ACRO, ARM),          // known flip -> armed
    evalAt(400, ACRO),               // UNKNOWN holds: still armed
    evalAt(500, ACRO, DIS),          // known flip -> disarmed
    evalAt(600, ACRO));
  assert.deepEqual(ans, [[], [], [], ["armed"], [], ["disarmed"], []]);
});

test("engine: an overlay frame only feeds armed; hidden mode text or home distance is not a loss", () => {
  const HOME = "2:\x11" + "12M";
  const ans = session(SET(), evalAt(0, ANGL, DIS, HOME),
    evalAt(100, "0:--- STATS ---"),            // stats screen, disarmed
    evalAt(200, "0:--- STATS ---"),
    evalAt(300, ANGL, DIS, HOME),              // back: nothing changed
    evalAt(400, ACRO, ARM, HOME),              // mode and arm change
    evalAt(500, "0:--- STATS ---"),            // stats again: disarmed only
    evalAt(600, ANGL, DIS, HOME));
  assert.deepEqual(ans[1], []);
  assert.deepEqual(ans[2], []);
  assert.deepEqual(ans[3], []);
  assert.deepEqual(ans[4], ["armed", "mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(ans[5], ["disarmed"]);
  // back from the overlay the mode edge is seen then, not while it was hidden
  assert.deepEqual(ans[6], ["mode exit ACRO", "mode enter ANGLE"]);
});

test("engine: INAV's 'DISARMED BY : FAILSAFE' stats line is not a failsafe; the arm splash is only armed", () => {
  const ans = session(SET(), evalAt(0, "0:TURT", DIS),
    evalAt(100, "0:DISARMED BY : FAILSAFE", "1:*** STATS 1/2 -> ***"),
    evalAt(200, "0:TURT", DIS),
    evalAt(300, "0:! ARMED !", "1:INAV VERSION: 9.1.0"),
    evalAt(400, "0:! ARMED !"),
    evalAt(500, "0:TURT", "1:ARMED"));
  assert.deepEqual(ans, [[], [], [], ["armed"], [], []]);
});

test("engine: a reset onto an overlay seeds the other facts on the next normal frame", () => {
  const ans = session(SET(), evalAt(0, "0:--- STATS ---"),   // seed: overlay, disarmed
    evalAt(100, ACRO, ARM),         // behind the overlay: ACRO + armed; only armed cues
    evalAt(200, ANGL, ARM));
  assert.deepEqual(ans[1], ["armed"]);
  assert.deepEqual(ans[2], ["mode exit ACRO", "mode enter ANGLE"]);
});

test("engine: an absent grid drops the history; the returning OSD seeds silently", () => {
  const ans = session(SET(), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, ARM),
    ["absent", "200"],
    evalAt(300, ANGL, DIS),          // new session: seeds, nothing
    evalAt(400, ACRO, ARM));
  assert.deepEqual(ans[1], ["armed", "mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(ans[2], []);
  assert.deepEqual(ans[3], []);
  assert.deepEqual(ans[4], ["armed", "mode enter ACRO", "mode exit ANGLE"]);
});

test("engine: home point locked and lost; a repeated lock inside home_duplicate_s stays quiet", () => {
  const HL = "2:\x11" + "50M", HO = "2:\x11-";
  const ans = session(SET("f", "0", "1", "2", "1", "30"), evalAt(0, ACRO, DIS, HO),
    evalAt(1000, ACRO, DIS, HL),         // locked
    evalAt(2000, ACRO, DIS, HO),         // lost
    evalAt(3000, ACRO, DIS, HL),         // locked again at 3 s: inside 30 s, quiet
    evalAt(32000, ACRO, DIS, HO),        // lost
    evalAt(33000, ACRO, DIS, HL));       // locked at 33 s: past 30 s since 1 s, cues
  assert.deepEqual(ans[1], ["home locked"]);
  assert.deepEqual(ans[2], ["home lost"]);
  assert.deepEqual(ans[3], []);
  assert.deepEqual(ans[4], ["home lost"]);
  assert.deepEqual(ans[5], ["home locked"]);
  // home_lock off: neither lock nor loss cues
  const off = session(SET("f", "0", "1", "2", "0"), evalAt(0, ACRO, DIS, HO), evalAt(1000, ACRO, DIS, HL), evalAt(2000, ACRO, DIS, HO));
  assert.deepEqual(off, [[], [], []]);
});

test("engine: rescue is a rising edge; failsafe/link lost repeat never; voltage changes never cue", () => {
  const ans = session(SET(), evalAt(0, DIS, "2:3.85V"),
    evalAt(100, DIS, "2:3.10V"),         // sag: nothing
    evalAt(200, DIS, "2:12.1A"),
    evalAt(300, DIS, "2:RESC"),
    evalAt(400, DIS, "2:RESC"),          // still: no repeat
    evalAt(500, DIS),                    // rescue left: no cue (rising only)
    evalAt(600, DIS, "2:!FS!"),
    evalAt(700, DIS, "2:!FS!"),          // still: no repeat
    evalAt(800, DIS, "2:FOO"),           // cleared
    evalAt(900, DIS, "2:RXLOSS"),
    evalAt(1000, DIS, "2:RXLOSS"));
  assert.deepEqual(ans, [[], [], [], ["rescue / RTH"], [], [], ["failsafe !"], [], [], ["link lost !"], []]);
});

/* ---- palette and queue ---------------------------------------------------------------- */

type Note = { hz: number; duty: number; ms: number };
const parse = (l: string): Note[] => l.trim().split(/\s+/).filter(Boolean).map((n) => {
  const [hz, duty, ms] = n.split("/").map(Number);
  return { hz, duty, ms };
});
const length = (p: Note[]) => p.reduce((t, n) => t + n.ms + (n.duty ? 6 : 0), 0);
const CUE_KINDS = 9;

test("palette: every cue and mode has a designed pattern inside the buzzer's ranges", () => {
  const lines = run(["patterns"])[0];
  const parsed = lines.map((l) => {
    const m = l.match(/^(.*?)\s+(\d+\/\d+\/\d+.*)$/)!;
    return [m[1], parse(m[2])] as const;
  });
  const kinds = parsed.slice(0, CUE_KINDS);
  const modes = parsed.slice(CUE_KINDS);
  const check = (p: Note[], what: string) => {
    assert.ok(p.length >= 1, `${what}: has notes`);
    assert.ok(p[0].duty > 0, `${what}: starts sounding`);
    assert.ok(p[p.length - 1].duty > 0, `${what}: ends sounding`);
    for (let i = 0; i < p.length; i++) {
      const n = p[i];
      if (n.duty === 0) {
        assert.ok(i > 0 && p[i - 1].duty > 0, `${what}: rest ${i} follows a note`);
        assert.ok(n.hz === 0 && n.ms >= 30 && n.ms <= 60, `${what}: rest ${JSON.stringify(n)}`);
        continue;
      }
      assert.ok(n.hz >= 1500 && n.hz <= 5000, `${what}: hz ${n.hz}`);
      assert.ok(n.duty >= 1 && n.duty <= 18, `${what}: duty ${n.duty}`);
      assert.ok(n.ms >= 50 && n.ms <= 160, `${what}: ms ${n.ms}`);
    }
    assert.ok(length(p) <= 400, `${what}: ${length(p)} ms is a cue, not a melody`);
  };
  assert.equal(kinds.length, CUE_KINDS);
  assert.equal(modes.length, 8);
  for (const [name, p] of kinds) check(p, name);
  for (const [name, p] of modes) check(p, name);
  // mode enter: 1..4 high beeps (one per mode); mode exit: the same count, lower
  for (let m = 0; m < 4; m++) {
    const mode = ["ACRO", "ANGLE", "HORIZON", "TURTLE"][m];
    const en = modes.find(([n]) => n === "mode enter:" + mode)![1];
    const ex = modes.find(([n]) => n === "mode exit:" + mode)![1];
    assert.equal(en.filter((n) => n.duty).length, m + 1);
    assert.equal(ex.filter((n) => n.duty).length, m + 1);
    assert.ok(en[0].hz > ex[0].hz);
  }
  // the sounds the table tells apart are different patterns
  assert.equal(new Set(kinds.map(([, p]) => JSON.stringify(p))).size, CUE_KINDS);
});

test("palette: names for every cue kind and mode, and nothing past the end", () => {
  const lines = run(["names"])[0];
  const kinds = lines.filter((l) => l.startsWith("kind ")).map((l) => l.split(" ").slice(2).join(" "));
  assert.deepEqual(kinds, ["(null)", "failsafe", "link lost", "home locked", "home lost", "rescue / RTH", "armed", "disarmed",
    "mode enter", "mode exit", "(null)"]);
  const modes = lines.filter((l) => l.startsWith("mode ")).map((l) => l.split(" ").slice(2).join(" "));
  assert.deepEqual(modes, ["(null)", "ACRO", "ANGLE", "HORIZON", "TURTLE", "(null)"]);
});

test("palette: cue_pattern_ms is the notes plus DJI's ~6 ms switching around each sounding note", () => {
  const ans = run(["plen", "0"], ["plen", "7", "3"], ["plen", "8", "0"], ["plen", "4"]);
  assert.deepEqual(ans.map((a) => Number(a[0])), [398, 4 * (50 + 6) + 3 * 45, 56, 70 + 6 + 70 + 6 + 30 + 160 + 6]);
});

const K = { FAILSAFE: 0, LINK: 1, HOME_LOCKED: 2, HOME_LOST: 3, RESCUE: 4, ARMED: 5, DISARMED: 6, ENTER: 7, EXIT: 8 };
const offer = (kind: number, mode: number, urgent: number, ms: number) => ["queue", String(kind), String(mode), String(urgent), String(ms)];
const S = (policy: number) => SET("f", "0", "1", String(policy));
/** Queue steps after the settings line; one answer block per step. */
const qsession = (policy: number, ...steps: string[][]): string[][] => run(S(policy), ["qreset"], ...steps).slice(2);

test("queue: Skip (2) drops a cue that arrives while one plays", () => {
  const ans = qsession(2,
    offer(K.ENTER, 0, 0, 0), offer(K.EXIT, 1, 0, 10), offer(K.ARMED, 0, 0, 20),
    ["qfinish", "30"], ["qnext", "30"]);
  assert.deepEqual(ans[0], ["offer=1 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[1], ["offer=0 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[2], ["offer=0 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[3], ["playing=- pending=0"]);
  assert.deepEqual(ans[4], ["next=0 playing=- pending=0"]);
});

test("queue: Replace (0) keeps one pending cue; only an equal or higher priority takes the slot", () => {
  const ans = qsession(0,
    offer(K.ENTER, 0, 0, 0),            // playing
    offer(K.EXIT, 0, 0, 10),            // pending
    offer(K.ARMED, 0, 0, 20),           // armed beats mode exit: replaces
    offer(K.EXIT, 1, 0, 30),            // mode exit does not beat armed: dropped
    offer(K.DISARMED, 0, 0, 40),        // disarmed beats armed: replaces
    offer(K.EXIT, 2, 0, 45),            // mode exit does not beat disarmed: dropped
    offer(K.LINK, 0, 0, 46),            // link lost is urgent: interrupts; the slot keeps the better of disarmed and the interrupted mode enter
    offer(K.ARMED, 0, 0, 47),           // armed beats the newest pending (mode enter): takes the one slot
    ["qfinish", "50"],
    ["qnext", "50"],                    // disarmed
    ["qnext", "60"],                    // still playing
    ["qfinish", "70"],
    ["qnext", "80"],                    // armed
    ["qfinish", "90"],
    ["qnext", "100"]);                  // nothing pending
  assert.deepEqual(ans[0], ["offer=1 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[1], ["offer=0 playing=mode enter:ACRO pending=1 mode exit:ACRO"]);
  assert.deepEqual(ans[2], ["offer=0 playing=mode enter:ACRO pending=1 armed"]);
  assert.deepEqual(ans[3], ["offer=0 playing=mode enter:ACRO pending=1 armed"]);
  assert.deepEqual(ans[4], ["offer=0 playing=mode enter:ACRO pending=1 disarmed"]);
  assert.deepEqual(ans[5], ["offer=0 playing=mode enter:ACRO pending=1 disarmed"]);
  assert.deepEqual(ans[6], ["offer=1 playing=link lost pending=1 disarmed"]);
  assert.deepEqual(ans[7], ["offer=0 playing=link lost pending=1 disarmed"]);
  assert.deepEqual(ans[8], ["playing=- pending=1"]);
  assert.deepEqual(ans[9], ["next=1 playing=disarmed pending=0"]);
  assert.deepEqual(ans[10], ["next=0 playing=disarmed pending=0"]);
  assert.deepEqual(ans[12], ["next=0 playing=- pending=0"]);
  // under Replace the interrupted cue takes the empty slot, and replaces a less important one
  const intr = qsession(0, offer(K.EXIT, 0, 0, 0), offer(K.ENTER, 1, 0, 10), offer(K.FAILSAFE, 0, 0, 20));
  assert.deepEqual(intr[2], ["offer=1 playing=failsafe pending=1 mode enter:ANGLE"]);
  const intr2 = qsession(0, offer(K.EXIT, 0, 0, 0), offer(K.ENTER, 1, 0, 10), offer(K.ARMED, 0, 0, 15), offer(K.FAILSAFE, 0, 0, 20));
  assert.deepEqual(intr2[3], ["offer=1 playing=failsafe pending=1 armed"]);
  // an equal priority takes the pending slot
  const eq = qsession(0, offer(K.ENTER, 0, 0, 0), offer(K.EXIT, 0, 0, 10), offer(K.EXIT, 3, 0, 20));
  assert.deepEqual(eq[2], ["offer=0 playing=mode enter:ACRO pending=1 mode exit:TURTLE"]);
});

test("queue: Queue (1) keeps up to four pending cues in priority order and drops only worse ones", () => {
  const ans = qsession(1,
    offer(K.EXIT, 0, 0, 0),             // 0: playing
    offer(K.EXIT, 1, 0, 10),            // 1
    offer(K.ENTER, 2, 0, 20),           // 2
    offer(K.ARMED, 3, 0, 30),           // 3
    offer(K.DISARMED, 0, 0, 40),        // 4: full: disarmed, armed, enter, exit
    offer(K.RESCUE, 0, 0, 49),          // 5: rescue goes first, mode exit falls off
    offer(K.EXIT, 3, 0, 50),            // 6: mode exit loses to every pending one: dropped
    offer(K.HOME_LOST, 0, 0, 60),       // 7: home lost beats mode enter: mode enter falls off
    ["qfinish", "70"], ["qnext", "70"], // 8, 9: rescue
    ["qfinish", "80"], ["qnext", "90"], // 10, 11: home lost
    ["qfinish", "100"], ["qnext", "110"], // 12, 13: disarmed
    ["qfinish", "120"], ["qnext", "130"], // 14, 15: armed
    ["qfinish", "140"], ["qnext", "150"]); // 16, 17: nothing left
  assert.deepEqual(ans[4], ["offer=0 playing=mode exit:ACRO pending=4 disarmed armed mode enter:HORIZON mode exit:ANGLE"]);
  assert.deepEqual(ans[5], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH disarmed armed mode enter:HORIZON"]);
  assert.deepEqual(ans[6], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH disarmed armed mode enter:HORIZON"]);
  assert.deepEqual(ans[7], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH home lost disarmed armed"]);
  assert.deepEqual(ans[9], ["next=1 playing=rescue / RTH pending=3"]);
  assert.deepEqual(ans[11], ["next=1 playing=home lost pending=2"]);
  assert.deepEqual(ans[13], ["next=1 playing=disarmed pending=1"]);
  assert.deepEqual(ans[15], ["next=1 playing=armed pending=0"]);
  assert.deepEqual(ans[17], ["next=0 playing=- pending=0"]);
  const sweep = run(S(1), ["sweep", String(K.ENTER), "0", "10"]);
  assert.deepEqual(sweep[1], ["pending=4"]);
});

test("queue: a full Queue (1) gives a better cue the worst slot and it bubbles up from there", () => {
  const ans = qsession(1,
    offer(K.EXIT, 0, 0, 0),             // playing
    offer(K.ENTER, 0, 0, 10),           // pending: enter, exit, exit, exit
    offer(K.EXIT, 1, 0, 20),
    offer(K.EXIT, 2, 0, 30),
    offer(K.EXIT, 3, 0, 40),
    offer(K.RESCUE, 0, 0, 50),          // beats every pending one: takes the worst slot, sorts to front
    offer(K.ENTER, 1, 0, 60),           // prio 7 beats the worst (exit, 8): takes its slot, behind the equal enter
    offer(K.HOME_LOST, 0, 0, 70));      // prio 3 beats mode enter (7): takes its slot, stays behind rescue
  assert.deepEqual(ans[4], ["offer=0 playing=mode exit:ACRO pending=4 mode enter:ACRO mode exit:ANGLE mode exit:HORIZON mode exit:TURTLE"]);
  assert.deepEqual(ans[5], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH mode enter:ACRO mode exit:HORIZON mode exit:TURTLE"]);
  assert.deepEqual(ans[6], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH mode enter:ACRO mode enter:ANGLE mode exit:TURTLE"]);
  assert.deepEqual(ans[7], ["offer=0 playing=mode exit:ACRO pending=4 rescue / RTH home lost mode enter:ACRO mode enter:ANGLE"]);
});

test("queue: an urgent cue interrupts the playing one and goes first; the interrupted one waits", () => {
  const ans = qsession(2,
    offer(K.ENTER, 0, 0, 0),            // playing, Skip policy
    offer(K.DISARMED, 0, 0, 10),        // dropped by Skip
    offer(K.FAILSAFE, 0, 0, 20),        // urgent: interrupts; the interrupted cue waits
    offer(K.LINK, 0, 0, 30),            // urgent again: goes first; failsafe queues behind
    ["qfinish", "40"], ["qnext", "40"], // failsafe
    ["qfinish", "50"], ["qnext", "50"], // the interrupted mode enter
    ["qfinish", "60"], ["qnext", "60"]); // nothing left
  assert.deepEqual(ans[1], ["offer=0 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[2], ["offer=1 playing=failsafe pending=1 mode enter:ACRO"]);
  assert.deepEqual(ans[3], ["offer=1 playing=link lost pending=2 failsafe mode enter:ACRO"]);
  assert.deepEqual(ans[5], ["next=1 playing=failsafe pending=1"]);
  assert.deepEqual(ans[7], ["next=1 playing=mode enter:ACRO pending=0"]);
  assert.deepEqual(ans[9], ["next=0 playing=- pending=0"]);
  // the urgent flag on the event does the same for a kind not on the fixed urgent list
  const flagged = qsession(2, offer(K.ENTER, 0, 0, 0), offer(K.EXIT, 0, 1, 10));
  assert.deepEqual(flagged[1], ["offer=1 playing=mode exit:ACRO pending=1 mode enter:ACRO"]);
  // a full queue loses its lowest-priority pending cue, and pending never exceeds CUE_QUEUE_MAX
  const full = qsession(1,
    offer(K.EXIT, 0, 0, 0), offer(K.EXIT, 1, 0, 10), offer(K.EXIT, 2, 0, 20), offer(K.EXIT, 3, 0, 30),
    offer(K.ENTER, 0, 0, 40), offer(K.FAILSAFE, 0, 0, 50));
  assert.deepEqual(full[4], ["offer=0 playing=mode exit:ACRO pending=4 mode enter:ACRO mode exit:ANGLE mode exit:HORIZON mode exit:TURTLE"]);
  assert.deepEqual(full[5], ["offer=1 playing=failsafe pending=4 mode enter:ACRO mode exit:ANGLE mode exit:HORIZON mode exit:ACRO"]);
});

test("engine: verify_polls counts polls (3 polls commit on the third, a glitch resets) and the quiet gap is inclusive", () => {
  const polls = session(SET("f", "0", "3"), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, DIS), evalAt(200, ACRO, DIS), evalAt(300, ACRO, DIS));
  assert.deepEqual(polls[1], []);
  assert.deepEqual(polls[2], []);
  assert.deepEqual(polls[3], ["mode enter ACRO", "mode exit ANGLE"]);
  // quiet_s 3: an edge 2900 ms after the last cue is dropped, one exactly 3000 ms after it cues
  const gap = session(SET("f", "3"), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, DIS),            // cues at 100: enter ACRO, exit ANGLE
    evalAt(3000, ANGL, DIS),           // 2900 ms after 100: dropped (the edge is consumed)
    evalAt(3100, ACRO, DIS),           // 3000 ms after 100: may cue
    evalAt(6100, ANGL, DIS),           // exactly 3000 ms after 3100: may cue
    evalAt(9100, ACRO, DIS));          // exactly 3000 ms after 6100: may cue
  assert.deepEqual(gap[1], ["mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(gap[2], []);
  assert.deepEqual(gap[3], ["mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(gap[4], ["mode exit ACRO", "mode enter ANGLE"]);
  assert.deepEqual(gap[5], ["mode enter ACRO", "mode exit ANGLE"]);
});

test("engine: home_duplicate_s 0 means no limit on repeated home-locked cues", () => {
  const HL = "2:\x11" + "50M", HO = "2:\x11-";
  const ans = session(SET("f", "0", "1", "2", "1", "0"), evalAt(0, ACRO, DIS, HO),
    evalAt(100, ACRO, DIS, HL), evalAt(200, ACRO, DIS, HO), evalAt(300, ACRO, DIS, HL));
  assert.deepEqual(ans[1], ["home locked"]);
  assert.deepEqual(ans[2], ["home lost"]);
  assert.deepEqual(ans[3], ["home locked"]);
  // home_duplicate_s 0 also keeps a first lock (have_home is false only until the first cue)
  const first = session(SET("f", "0", "1", "2", "1", "0"), evalAt(0, ACRO, DIS, HO), evalAt(100, ACRO, DIS, HL));
  assert.deepEqual(first[1], ["home locked"]);
});

test("engine: only watched mode bits cue; an unwatched bit entering or leaving stays silent", () => {
  // mask 1 (ACRO only): ANGLE leaving and entering never sounds, ACRO's own edges do
  const ans = session(SET("1"), evalAt(0, ANGL, DIS),
    evalAt(100, ACRO, DIS),
    evalAt(200, ANGL, DIS),
    evalAt(300, "0:HOR ", DIS));
  assert.deepEqual(ans[1], ["mode enter ACRO"]);
  assert.deepEqual(ans[2], ["mode exit ACRO"]);
  assert.deepEqual(ans[3], []);
});

test("queue: sweep under every policy never exceeds CUE_QUEUE_MAX and the queue stays priority-sorted", () => {
  const ORDER: Record<string, number> = {
    "failsafe": 0, "link lost": 1, "rescue / RTH": 2, "home lost": 3, "home locked": 4, "disarmed": 5,
    "armed": 6, "mode enter": 7, "mode exit": 8,
  };
  const rank = (name: string) => ORDER[name.split(":")[0]];
  for (const policy of [1, 0]) {
    for (const k of [0, 1, 2, 3, 4, 5, 6, 7, 8]) {
      const steps: string[][] = [offer(K.EXIT, 0, 0, 0)];
      for (let i = 0; i < 10; i++) steps.push(offer((k + i) % 9, i % 4, 0, 10 + i));
      steps.push(["qprios"]);
      const ans = qsession(policy, ...steps);
      const line = ans[ans.length - 1][0];
      const n = Number(line.match(/^pending=(\d+)/)![1]);
      assert.ok(n >= 0 && n <= 4, `pending=${n} policy=${policy} kind=${k}`);
      const names = line.split("|").slice(1);
      assert.equal(names.length, n);
      for (let i = 1; i < names.length; i++) {
        assert.ok(rank(names[i - 1]) <= rank(names[i]), `policy=${policy} kind=${k}: ${line}`);
      }
    }
  }
});

test("engine: the first known armed value must hold for verify_polls polls; a one-frame glitch is not adopted", () => {
  const ans = session(SET("f", "0", "2"), evalAt(0, ACRO),          // seed: no armed indicator, UNKNOWN
    evalAt(100, ACRO, ARM),          // 1st poll of the first known value: not adopted yet
    evalAt(200, ACRO),               // UNKNOWN again: the candidate is dropped with the glitch
    evalAt(300, ACRO, DIS),          // 1st poll of DISARMED
    evalAt(400, ACRO, DIS),          // 2nd poll: adopted silently, no cue
    evalAt(600, ACRO, ARM),          // 1st poll of ARMED
    evalAt(700, ACRO, ARM));         // 2nd poll: committed flip -> armed
  assert.deepEqual(ans, [[], [], [], [], [], [], ["armed"]]);
});

test("engine: facts_read on an absent grid leaves armed UNKNOWN, not disarmed", () => {
  assert.equal(run(["factsabs"])[0][0], "any=0 armed=-1 modes=0 rescue=0 failsafe=0 link=0 home=0 overlay=0");
});

test("engine: an absent grid after an overlay seed drops the overlay too; the returning OSD seeds whole", () => {
  const ans = session(SET(), evalAt(0, "0:--- STATS ---"),   // seed: overlay, disarmed
    ["absent", "50"],
    evalAt(100, ACRO, DIS),         // new session: whole grid seeds, nothing
    evalAt(200, ANGL, DIS));
  assert.deepEqual(ans, [[], [], [], ["mode exit ACRO", "mode enter ANGLE"]]);
});

test("engine: verify_polls is clamped to 255, so a large value cannot freeze every fact", () => {
  const steps: string[][] = [evalAt(0, ANGL, DIS)];
  for (let i = 1; i <= 260; i++) steps.push(evalAt(i * 100, ACRO, DIS));
  const ans = session(SET("f", "0", "300"), ...steps);
  assert.deepEqual(ans[254], []);
  assert.deepEqual(ans[255], ["mode enter ACRO", "mode exit ANGLE"]);
  assert.deepEqual(ans[256], []);
});

test("queue: the interrupted cue keeps its place in priority order among pending cues", () => {
  const ans = qsession(1,
    offer(K.EXIT, 0, 0, 0),             // playing mode exit:ACRO (lowest priority)
    offer(K.RESCUE, 0, 0, 10),          // pending: rescue
    offer(K.HOME_LOCKED, 0, 0, 20),     // pending: rescue, home locked
    offer(K.FAILSAFE, 0, 0, 30),        // urgent: interrupts
    ["qfinish", "40"], ["qnext", "40"], // rescue
    ["qfinish", "50"], ["qnext", "50"], // home locked
    ["qfinish", "60"], ["qnext", "60"], // the interrupted mode exit, still mode exit:ACRO
    ["qfinish", "70"], ["qnext", "70"]);
  assert.deepEqual(ans[2], ["offer=0 playing=mode exit:ACRO pending=2 rescue / RTH home locked"]);
  assert.deepEqual(ans[3], ["offer=1 playing=failsafe pending=3 rescue / RTH home locked mode exit:ACRO"]);
  assert.deepEqual(ans[5], ["next=1 playing=rescue / RTH pending=2"]);
  assert.deepEqual(ans[7], ["next=1 playing=home locked pending=1"]);
  assert.deepEqual(ans[9], ["next=1 playing=mode exit:ACRO pending=0"]);
  assert.deepEqual(ans[11], ["next=0 playing=- pending=0"]);
});
