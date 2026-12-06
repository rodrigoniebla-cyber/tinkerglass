// Buttons, from the host: evdev events written with toybox `sendevent` into the
// same input devices the hardware buttons use (contract `keys`). For UI work by
// hand (web remote) and by agents (`tg dev key`).
import { device } from "./contract.ts";
import { shOk, type Device } from "./device.ts";

export type KeyName = keyof typeof device.keys;
export const KEYS = Object.keys(device.keys) as KeyName[];

export const isKey = (s: string): s is KeyName => (KEYS as string[]).includes(s);

/** Shell line for one key: tap (down, hold, up), down or up. Each change is followed by SYN_REPORT. */
export function keyScript(name: KeyName, action: "tap" | "down" | "up" = "tap", holdMs: number = device.key_hold_ms): string {
  const k = device.keys[name];
  const node = `${device.paths.input_dir}/${k.dev}`;
  const ev = (v: number) => `sendevent ${node} ${k.type} ${k.code} ${v} && sendevent ${node} 0 0 0`;
  if (action === "down") return ev(1);
  if (action === "up") return ev(0);
  return `${ev(1)} && sleep ${Math.max(0.02, holdMs / 1000).toFixed(2)} && ${ev(0)}`;
}

/** Press keys one after another, e.g. ["DOWN", "DOWN", "OK"]. */
export async function pressKeys(dev: Device, keys: KeyName[], opts: { holdMs?: number; gapMs?: number } = {}): Promise<void> {
  const gap = Math.max(0, opts.gapMs ?? 250) / 1000;
  const script = keys.map((k) => keyScript(k, "tap", opts.holdMs)).join(` && sleep ${gap.toFixed(2)} && `);
  if (script) await shOk(dev, script);
}
