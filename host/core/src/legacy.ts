// Old natartos installs (upstream or the zuim fork): detect and remove, so
// tinkerglass can take over. natartos has no init script, so it only runs when a
// tool started it from a shell; its files alone are inactive. A real install
// removes them automatically; a RAM try leaves them alone.
//
// Only natartos' own files are removed; the precompiled_sepolicy backup is NOT
// copied back (natartos never changed that file, and rewriting a boot-critical
// file is the risky part).
//
// Leftovers in /data (natartos' state files, and the temp files and pushed
// bridge of natartos-era PC streaming in /data/local/tmp) are removed by every
// real install, also when /vendor/natartos is gone already: tinkerglass and
// eyepiece-pc only use tinkerglass's own paths.
//
// Process matching uses `inje[c]t.sh`: the pattern matches natartos'
// command line but not this shell's or grep's own (which contain the pattern
// text). One grep over all command lines: a loop running `tr` per process took
// 8 s on the goggles.
import { device } from "./contract.ts";
import { shq, shOk, type Device } from "./device.ts";

export interface LegacyInstall {
  present: boolean;
  running: boolean;
  version: string | null;
  /** natartos-era files in /data (state, temp files, a pushed bridge) */
  leftovers: boolean;
}

const LEFTOVERS = [
  "/data/.natartos_bootcount", "/data/.natartos_status", "/data/.natartos_disabled",
  "/data/local/tmp/natartos*", "/data/local/tmp/fb_*", "/data/local/tmp/screencap.*",
  "/data/local/tmp/open_log.txt", "/data/local/tmp/debug_script_*", "/data/local/tmp/dm_noverity",
  // natartos-era PC streaming (eyepiece_bridge, pushed by eyepiece-pc): binary, lock, log, DHCP files
  "/data/local/tmp/eyepiece", "/data/local/tmp/eyepiece.lock", "/data/local/tmp/eyepiece.log*",
].join(" ");

const ROOT = device.paths.legacy_natartos;
/** Runs `action` with $p = the pid of each natartos inject.sh process. */
const EACH_INJECT = (action: string) =>
  `for f in $(grep -ls 'natartos/inje[c]t.sh' /proc/[0-9]*/cmdline 2>/dev/null); do p=\${f#/proc/}; p=\${p%/cmdline}; ${action}; done`;

export async function detectLegacy(dev: Device): Promise<LegacyInstall> {
  const r = await dev.sh(
    `[ -d ${shq(ROOT)} ] && echo dir; ` +
    `grep -o '"natartos_version"[^,]*' ${shq(`${ROOT}/manifest.json`)} 2>/dev/null; ` +
    EACH_INJECT("echo running") + "; " +
    `for f in ${LEFTOVERS}; do [ -e "$f" ] && echo leftover && break; done; true`,
  );
  const v = r.out.match(/"natartos_version"\s*:\s*"([^"]*)"/);
  return {
    present: /\bdir\b/.test(r.out), running: /\brunning\b/.test(r.out), version: v ? v[1] : null,
    leftovers: /\bleftover\b/.test(r.out),
  };
}

export async function removeLegacy(dev: Device, log: (s: string) => void): Promise<void> {
  const before = await detectLegacy(dev);
  if (before.running) {
    log("stopping natartos…");
    await dev.sh(`${EACH_INJECT("kill -9 $p")}; ` +
      "kill $(pidof doom_goggles fb_receiver eyepiece_bridge 2>/dev/null) 2>/dev/null; " +
      "stop dji_glasses; sleep 1; start dji_glasses; true");
  }
  if (before.present) await removeVendorDir(dev, before, log);
  if (before.leftovers) {
    log("removing natartos-era leftovers from /data…");
    await dev.sh(`kill $(pidof eyepiece_bridge 2>/dev/null) 2>/dev/null; rm -rf ${LEFTOVERS}; true`);
  }
}

async function removeVendorDir(dev: Device, before: LegacyInstall, log: (s: string) => void): Promise<void> {
  log(`removing natartos${before.version ? ` ${before.version}` : ""} from ${ROOT} (it was not running at boot)…`);
  await shOk(dev, "mount -o remount,rw /vendor");
  try {
    await dev.sh(`rm -rf ${shq(ROOT)} /vendor/custom/extern_bitmap /vendor/etc/init/persist_adb.rc; sync`);
  } finally {
    await dev.sh("mount -o remount,ro /vendor");
  }
  const ro = await dev.sh("grep ' /vendor ' /proc/mounts");
  if (!/\sro[,\s]/.test(ro.out)) throw new Error("/vendor is NOT read-only after removing natartos; power-cycle the goggles");
  if ((await detectLegacy(dev)).present) throw new Error(`${ROOT} is still there`);
  log("natartos removed; /vendor is read-only");
}
