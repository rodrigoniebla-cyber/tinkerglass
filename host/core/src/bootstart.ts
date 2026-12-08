// Boot start as people see it: what it does, when it turns itself off, and its state, in
// one place for `tg boot`/`tg status` and the web app. The behaviour is tgd's (session.c, boot.c;
// docs/safety.md); the numbers come from the contract.
import { device } from "./contract.ts";
import type { TgdStatus } from "./tgd.ts";

const minutes = (s: number) => (s % 60 === 0 ? `${s / 60}` : `${(s / 60).toFixed(1)}`);
const count = (n: number) => ["no", "one", "two", "three", "four"][n] ?? String(n);

/** The rules, in plain words. `again` names how to switch it on again ("here", "./tg boot on"). */
export function bootStartNote(again = "here") {
  return {
    what: "The mods start by themselves at every normal power-on, about 20 s in, after the stock menu.",
    oneBoot: {
      title: "Skipped for one boot only",
      items: [
        "you tap BACK repeatedly in the first ~25 s after power-on",
        "the goggles start in charging mode (switched off on USB)",
        "DJI is about to test a firmware update",
      ],
    },
    untilOn: {
      title: `Turned off until you switch it on again ${again}`,
      items: [
        `${count(device.limits.boot_attempts_max)} starts in a row failed to run ${minutes(device.limits.boot_stable_s)} minutes without trouble (a crash, a hang or a power cut; a normal switch-off is fine)`,
        "DJI updated the goggles' firmware",
        "DJI cleared the goggles' cache",
      ],
    },
  };
}

/** The note as text lines (the CLI). */
export function bootStartText(again: string): string {
  const n = bootStartNote(again);
  return [n.what, `${n.oneBoot.title}: ${n.oneBoot.items.join("; ")}.`, `${n.untilOn.title}: ${n.untilOn.items.join("; ")}.`].join("\n");
}

export type BootStartState =
  | "unavailable"   // this firmware has no known boot trigger
  | "off"
  | "on"
  | "paused"        // armed, but tgd turned it off until it is armed again
  | "unknown";      // tgd could not read its state (the ADB shell where SELinux stays enforcing)

/** Why tgd could not read its boot state, or null. tgd's directory check says "cannot stat …"
 *  only when a directory exists but may not be looked at (missing is "… missing"): then armed,
 *  the kill switch and the attempts are not known, whatever status says. */
export function stateUnreadable(s: TgdStatus | null): string | null {
  return s?.tree?.startsWith("cannot stat") ? s.tree : null;
}

/** Why an armed boot start does nothing until it is switched on again; null when it will run. */
export function bootStartPause(s: TgdStatus | null): string | null {
  if (!s?.armed) return null;
  if (s.attempts >= s.attempts_max)
    return `${count(s.attempts)} starts in a row didn't run ${minutes(device.limits.boot_stable_s)} minutes without trouble`;
  if (s.build.installed && s.build.current !== s.build.installed) return "the goggles' firmware changed since the install";
  if (s.boot_trigger === false) return "the boot hook is missing (DJI cleared the cache)";
  return null;
}

export function bootStartState(s: TgdStatus | null, firmwareHasTrigger: boolean): BootStartState {
  if (!firmwareHasTrigger) return "unavailable";
  if (stateUnreadable(s)) return "unknown";
  if (!s?.armed) return "off";
  return bootStartPause(s) ? "paused" : "on";
}

/** status.last_boot ("<ISO time> <what>") as { at, text, tone } for display. */
export function lastBoot(s: TgdStatus | null): { at: Date | null; text: string; tone: "ok" | "warn" | "bad" | "idle" } | null {
  const raw = s?.last_boot?.trim();
  if (!raw) return null;
  const m = /^(\d{4}-\d\d-\d\dT\S+)\s+(.*)$/.exec(raw);
  const at = m ? new Date(m[1]) : null, what = m ? m[2] : raw;
  const map: [RegExp, string, "ok" | "warn" | "bad" | "idle"][] = [
    [/^ok \(shut down/, "started fine (switched off early, that's fine)", "ok"],
    [/^ok\b/, "started fine", "ok"],
    [/^healthy, not yet stable/, "started, still within the first minutes", "ok"],
    [/^bypassed/, "skipped: BACK at power-on", "idle"],
    [/^skipped: firmware build changed/, "skipped: the firmware changed", "warn"],
    [/^skipped: /, what, "idle"],
    [/^paused/, "paused after starts that went wrong", "bad"],
    [/^failed: boot start paused/, "failed, boot start paused", "bad"],
    [/^failed/, what, "bad"],
  ];
  for (const [re, text, tone] of map) if (re.test(what)) return { at: at && !Number.isNaN(at.getTime()) ? at : null, text, tone };
  return { at, text: what, tone: "idle" };
}
