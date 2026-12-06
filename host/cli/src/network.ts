// `tg network`: the network mod's settings from the command line, checked as the goggles' program checks them
// (mods/network/web/settings.ts); the password is shown only when asked for.
import { AP_ADDRESS, FIELDS, invalid, LIMITS, MODES, problems, pskState, type Mode, type Network } from "../../../mods/network/web/settings.ts";

/** Flags the command takes besides the settings. */
const OTHER = ["show-psk", "json", "serial"];

/** The settings the flags change, checked; an unknown flag is refused rather than ignored (a
 *  mistyped password flag must not look like it worked). */
export function networkChanges(flags: Map<string, string | true>): Partial<Network> {
  for (const k of flags.keys()) if (!(FIELDS as readonly string[]).includes(k) && !OTHER.includes(k)) throw new Error(`unknown flag --${k}`);
  const out: Partial<Network> = {};
  for (const field of FIELDS) {
    const v = flags.get(field);
    if (v === undefined) continue;
    if (v === true) throw new Error(field === "psk" ? "--psk needs a value: --psk=PASSWORD, or --psk= for an open network" : `--${field} needs a value`);
    const why = invalid(field, v);
    if (why) throw new Error(`--${field} ${why}`);
    if (field === "mode") out.mode = v as Mode;
    else if (field === "channel") out.channel = Number(v);
    else out[field] = v;
  }
  return out;
}

const MODE: Record<Mode, string> = {
  off: "off: nothing is brought up (Screen Cast uses USB)",
  ap: "ap: the goggles' own Wi-Fi hotspot",
  join: "join: the goggles join a Wi-Fi network",
};
const PSK = { default: "the public default: change it (--psk=)", open: "none: an open network", set: "set (--show-psk shows it)" };

/** Human lines; the password only with `showPsk`. */
export function networkText(n: Network, showPsk: boolean): string {
  const lines = [
    `mode:      ${MODE[n.mode]}`,
    `name:      ${n.ssid}`,
    `password:  ${showPsk ? (n.psk || "(none: an open network)") : PSK[pskState(n.psk)]}`,
    `channel:   ${n.channel} (2.4 GHz, hotspot only)`,
  ];
  if (n.mode === "ap") lines.push(`address:   ${AP_ADDRESS}`);
  else if (n.mode === "join") lines.push("address:   given by the network's DHCP");
  for (const [f, why] of Object.entries(problems(n))) lines.push(`warning: the network program refuses the stored --${f}: it ${why}`);
  lines.push(
    "More → Network on the goggles brings it up and down; Screen Cast brings it up itself when the mode is not off.",
    n.mode === "off" ? "watch:     tg screencast (USB)" : "watch:     tg screencast --discover, or --host=ADDRESS",
  );
  return lines.join("\n");
}

/** For --json: the password's state, its value only with `showPsk`. */
export function networkJson(n: Network, showPsk: boolean) {
  const { psk, ...rest } = n;
  return { ...rest, pskState: pskState(psk), ...(showPsk ? { psk } : {}), address: n.mode === "ap" ? AP_ADDRESS : null, problems: problems(n) };
}

export const NETWORK_USAGE = `tg network [--mode=${MODES.join("|")}] [--ssid=NAME] [--psk=PASSWORD] [--channel=${LIMITS.channelMin}..${LIMITS.channelMax}] [--show-psk]`;
