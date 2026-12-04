// `tg dev probe` — one-shot recon for in-flight mod v0.2 work. Collects what
// the RESEARCH.md files in mods/camera_pip/, mods/font_engine/,
// mods/mobile_bitrate/ and mods/wifi/ said they need from a plugged-in
// Goggles 3, so we don't do it by hand each time.
import { connectDevice } from "./adb.ts";
import { DEV, register, type Args, type Out } from "./registry.ts";
import { type Device } from "../../core/src/device.ts";

const serial = (a: Args) =>
  typeof a.flags.get("serial") === "string" ? String(a.flags.get("serial")) : undefined;

interface SubDev { node: string; name: string }
interface VideoDev { node: string; name: string }
interface KernelModule { name: string; size: number; refcount: number }

interface Probe {
  camera: {
    subdevs: SubDev[];
    videos: VideoDev[];
    dji_binaries_present: string[];
    note: string;
  };
  wifi: {
    modules_available: string[];
    modules_loaded: KernelModule[];
    binaries_present: string[];
    wlan0_up: boolean;
    sdio_devices: string[];
    note: string;
  };
  font: {
    ttf_or_otf_count: number;
    freetype_lib_present: boolean;
    dji_glasses_pid: number | null;
    dji_glasses_maps_rodata_count: number | null;
    note: string;
  };
  bitrate: {
    liveview_binaries_present: string[];
    dji_cst_pid: number | null;
    note: string;
  };
}

async function sh(dev: Device, cmd: string): Promise<string> {
  const r = await dev.sh(`{ ${cmd}\n} 2>/dev/null`);
  return r.out;
}

async function cameraProbe(dev: Device): Promise<Probe["camera"]> {
  const subOut = await sh(
    dev,
    `for n in /sys/class/video4linux/v4l-subdev*/name; do echo "$(dirname $n | xargs basename) $(cat $n)"; done`,
  );
  const subdevs: SubDev[] = subOut
    .split("\n")
    .map((l) => l.trim())
    .filter(Boolean)
    .map((l) => {
      const i = l.indexOf(" ");
      return { node: l.slice(0, i), name: l.slice(i + 1) };
    });
  const vidOut = await sh(
    dev,
    `for n in /sys/class/video4linux/video*/name; do echo "$(dirname $n | xargs basename) $(cat $n)"; done`,
  );
  const videos: VideoDev[] = vidOut
    .split("\n")
    .map((l) => l.trim())
    .filter(Boolean)
    .map((l) => {
      const i = l.indexOf(" ");
      return { node: l.slice(0, i), name: l.slice(i + 1) };
    });
  const bins = (
    await sh(
      dev,
      `ls /system/bin 2>/dev/null | grep -E "^(dji_camera|start_cam|cam_dt)" | head`,
    )
  )
    .split("\n")
    .map((s) => s.trim())
    .filter(Boolean);
  return {
    subdevs,
    videos,
    dji_binaries_present: bins,
    note:
      "To identify the Real View sensor at runtime, open each subdev whose name starts with 'snsr_' and call VIDIOC_SUBDEV_G_FMT — the one matching the goggles' outward camera resolution is the candidate for camera_pip.",
  };
}

async function wifiProbe(dev: Device): Promise<Probe["wifi"]> {
  const avail = (await sh(dev, `ls /system/lib/modules | grep -iE "wl|sprd|uwe|cfg80211"`))
    .split("\n")
    .map((s) => s.trim())
    .filter(Boolean);
  const loadedRaw = (await sh(dev, `cat /proc/modules`)).split("\n").filter(Boolean);
  const loaded: KernelModule[] = loadedRaw
    .map((l) => {
      const parts = l.split(/\s+/);
      return { name: parts[0] ?? "", size: Number(parts[1] ?? "0"), refcount: Number(parts[2] ?? "0") };
    })
    .filter((m) => /wl|sprd|uwe|cfg80211|mac80211|dji_wl/i.test(m.name));
  const bins = (
    await sh(dev, `ls /system/bin | grep -E "^(wpa_|hostapd|iw$|dhcp|udhcpc)" | head`)
  )
    .split("\n")
    .map((s) => s.trim())
    .filter(Boolean);
  const wlan0 = (await sh(dev, `ip link show wlan0 2>&1 | grep -q 'state UP' && echo yes || echo no`)).trim();
  const sdio = (await sh(dev, `ls /sys/bus/sdio/devices 2>/dev/null`))
    .split("\n")
    .map((s) => s.trim())
    .filter(Boolean);
  return {
    modules_available: avail,
    modules_loaded: loaded,
    binaries_present: bins,
    wlan0_up: wlan0 === "yes",
    sdio_devices: sdio,
    note: avail.includes("sprdwl_ng.ko")
      ? "sprdwl_ng.ko is the netdev driver and is present but likely NOT loaded; see mods/wifi/RESEARCH.md for the bring-up recipe."
      : "sprdwl_ng.ko is missing from /system/lib/modules — firmware mismatch or stripped build.",
  };
}

async function fontProbe(dev: Device): Promise<Probe["font"]> {
  const ttfCount = Number(
    (await sh(dev, `find /system /vendor -name "*.ttf" -o -name "*.otf" 2>/dev/null | wc -l`)).trim() || "0",
  );
  const ftPresent =
    (await sh(dev, `find /system/lib* /vendor/lib* -iname "*freetype*" -o -iname "*ft2*" 2>/dev/null | head -1`)).trim().length > 0;
  const pidStr = (await sh(dev, `pidof dji_glasses | awk '{print $1}'`)).trim();
  const pid = pidStr && !isNaN(Number(pidStr)) ? Number(pidStr) : null;
  let rodata: number | null = null;
  if (pid !== null) {
    const maps = await sh(dev, `cat /proc/${pid}/maps 2>/dev/null`);
    rodata = maps.split("\n").filter((l) => / r--p /.test(l)).length;
  }
  return {
    ttf_or_otf_count: ttfCount,
    freetype_lib_present: ftPresent,
    dji_glasses_pid: pid,
    dji_glasses_maps_rodata_count: rodata,
    note:
      "No TTF/OTF/freetype means the glyph atlas is baked into a private library. If dji_glasses is running, grep its /proc/<pid>/maps for large read-only pages; the atlas is one of them. See mods/font_engine/RESEARCH.md.",
  };
}

async function bitrateProbe(dev: Device): Promise<Probe["bitrate"]> {
  const bins = (
    await sh(dev, `ls /system/bin | grep -iE "^(dji_cst|dji_main|dji_agent|TAppEncoder|liveview)" | head`)
  )
    .split("\n")
    .map((s) => s.trim())
    .filter(Boolean);
  const cstStr = (await sh(dev, `pidof dji_cst | awk '{print $1}'`)).trim();
  const cst = cstStr && !isNaN(Number(cstStr)) ? Number(cstStr) : null;
  return {
    liveview_binaries_present: bins,
    dji_cst_pid: cst,
    note:
      "The live-view encoder bitrate is set over DUML — needs to be sniffed while a user moves the stock bitrate slider. See mods/mobile_bitrate/RESEARCH.md.",
  };
}

register(`${DEV}probe`, {
  summary:
    "one-shot recon for in-flight v0.2 work on the camera_pip, font_engine, mobile_bitrate and wifi mods; prints what's on the goggles and what each mod's RESEARCH.md still needs",
  usage: "tg dev probe [--serial=S]",
  run: async (a, out) => {
    const dev = await connectDevice(serial(a));
    const probe: Probe = {
      camera: await cameraProbe(dev),
      wifi: await wifiProbe(dev),
      font: await fontProbe(dev),
      bitrate: await bitrateProbe(dev),
    };
    if (a.json) {
      out("", { ok: true, probe });
      return 0;
    }
    out("=== camera_pip ===");
    out(`  subdevs: ${probe.camera.subdevs.length}`);
    for (const s of probe.camera.subdevs) out(`    ${s.node.padEnd(16)} ${s.name}`);
    out(`  video nodes: ${probe.camera.videos.length}`);
    for (const v of probe.camera.videos) out(`    ${v.node.padEnd(10)} ${v.name}`);
    out(`  dji binaries: ${probe.camera.dji_binaries_present.join(", ")}`);
    out(`  ${probe.camera.note}`);
    out("");
    out("=== wifi ===");
    out(`  wlan0 up: ${probe.wifi.wlan0_up}`);
    out(`  sdio devices: ${probe.wifi.sdio_devices.join(", ") || "none"}`);
    out(`  modules available in /system/lib/modules: ${probe.wifi.modules_available.join(", ") || "none"}`);
    out(`  modules loaded (wifi-related): ${probe.wifi.modules_loaded.map((m) => m.name).join(", ") || "none"}`);
    out(`  binaries: ${probe.wifi.binaries_present.join(", ")}`);
    out(`  ${probe.wifi.note}`);
    out("");
    out("=== font_engine ===");
    out(`  TTF/OTF files on device: ${probe.font.ttf_or_otf_count}`);
    out(`  freetype lib present: ${probe.font.freetype_lib_present}`);
    out(`  dji_glasses pid: ${probe.font.dji_glasses_pid ?? "not running"}`);
    if (probe.font.dji_glasses_maps_rodata_count !== null) {
      out(`  read-only mmap regions (candidate atlases): ${probe.font.dji_glasses_maps_rodata_count}`);
    }
    out(`  ${probe.font.note}`);
    out("");
    out("=== mobile_bitrate ===");
    out(`  live-view binaries: ${probe.bitrate.liveview_binaries_present.join(", ")}`);
    out(`  dji_cst pid: ${probe.bitrate.dji_cst_pid ?? "not running"}`);
    out(`  ${probe.bitrate.note}`);
    out("");
    out("=== deeper on-device probes (after `tg dev push <mod>`) ===");
    out("  /vendor/tinkerglass/current/mods/camera_pip/bin/camera_probe");
    out("     opens each v4l-subdev read-only and prints VIDIOC_SUBDEV_G_FMT");
    out("  /vendor/tinkerglass/current/mods/font_engine/bin/font_probe");
    out("     dji_glasses /proc/<pid>/maps sorted by r--p size (candidate atlases)");
    out("  /vendor/tinkerglass/current/mods/mobile_bitrate/bin/duml_probe");
    out("     DUML endpoint candidates with the process holding each");
    return 0;
  },
});
