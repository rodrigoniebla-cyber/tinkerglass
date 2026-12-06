// The network mod's settings (mod.json `config`), checked as the program checks them
// (src/net_config.c). Shared by the panel and `tg network`.
import { device } from "#core/contract.ts";
import manifest from "../mod.json" with { type: "json" };

export type Mode = "off" | "ap" | "join";
export const MODES: readonly Mode[] = ["off", "ap", "join"];

/** The settings, named as their config keys. */
export const FIELDS = ["mode", "ssid", "psk", "channel"] as const;
export type Field = (typeof FIELDS)[number];

export interface Network {
  mode: Mode;
  ssid: string;
  psk: string;
  channel: number;
}

const c = manifest.config;
export const DEFAULTS: Network = { mode: c.mode.default as Mode, ssid: c.ssid.default, psk: c.psk.default, channel: c.channel.default };
/** The goggles' address on their own hotspot. */
export const AP_ADDRESS = device.wifi.ap_address;
export const LIMITS = {
  ssidMax: device.wifi.ssid_max, pskMin: device.wifi.psk_min, pskMax: device.wifi.psk_max,
  channelMin: device.wifi.channel_min, channelMax: device.wifi.channel_max,
};

const utf8 = new TextEncoder();

/** Quotes, backslashes and control characters go into hostapd's and wpa_supplicant's files
 *  unescaped, so the program refuses them; `ascii`: anything outside printable ASCII too. */
function badText(s: string, ascii: boolean): boolean {
  for (const ch of s) {
    const u = ch.codePointAt(0)!;
    if (u < 0x20 || u === 0x7f || ch === '"' || ch === "\\" || (ascii && u > 0x7e)) return true;
  }
  return false;
}

/** Why the program would refuse `value` (as stored: numbers in decimal) for `field`, or null. */
export function invalid(field: Field, value: string): string | null {
  switch (field) {
    case "mode":
      return MODES.includes(value as Mode) ? null : "must be off, ap or join";
    case "ssid": {
      const n = utf8.encode(value).length;
      if (n < 1 || n > LIMITS.ssidMax) return `must be 1 to ${LIMITS.ssidMax} bytes${n ? ` (this is ${n})` : ""}`;
      return badText(value, false) ? "cannot contain quotes, backslashes or control characters" : null;
    }
    case "psk":
      if (badText(value, true)) return "cannot contain quotes, backslashes, control or non-ASCII characters";
      return value.length && (value.length < LIMITS.pskMin || value.length > LIMITS.pskMax)
        ? `must be empty (an open network) or ${LIMITS.pskMin} to ${LIMITS.pskMax} characters (this is ${value.length})` : null;
    case "channel":
      return /^\d{1,3}$/.test(value) && Number(value) >= LIMITS.channelMin && Number(value) <= LIMITS.channelMax
        ? null : `must be ${LIMITS.channelMin} to ${LIMITS.channelMax}`;
  }
}

/** The settings as the program uses them: a missing or unusable value is its default, a channel out of range the nearest one. */
export function fromConfig(cfg: Record<string, string>): Network {
  const ch = /^\d+$/.test(cfg.channel ?? "") ? Number(cfg.channel) : DEFAULTS.channel;
  return {
    mode: MODES.includes(cfg.mode as Mode) ? (cfg.mode as Mode) : DEFAULTS.mode,
    ssid: cfg.ssid ?? DEFAULTS.ssid,
    psk: cfg.psk ?? DEFAULTS.psk,
    channel: Math.min(Math.max(ch, LIMITS.channelMin), LIMITS.channelMax),
  };
}

/** Values as the goggles store them, keyed by config key. */
export function toConfig(n: Partial<Network>): Record<string, string> {
  return Object.fromEntries(Object.entries(n).map(([f, v]) => [f, String(v)]));
}

/** What the program refuses of these settings, by field. */
export function problems(n: Partial<Network>): Partial<Record<Field, string>> {
  const out: Partial<Record<Field, string>> = {};
  for (const [f, v] of Object.entries(n) as [Field, Network[Field]][]) {
    const why = invalid(f, String(v));
    if (why) out[f] = why;
  }
  return out;
}

export type PskState = "default" | "open" | "set";
/** The password without showing it: the public default, none (an open network), or one of the user's. */
export const pskState = (psk: string): PskState => (psk === DEFAULTS.psk ? "default" : psk ? "set" : "open");
