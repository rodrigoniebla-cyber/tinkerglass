// Shared WebUSB state: the goggles' connection as every page sees it.
// Pages should read `gogglesState` for the status and call `connectGoggles()`
// from a user gesture (a click) when it is disconnected.
import { grantedAdbDevice, WebAdbDevice } from "$lib/webadb";

export type GogglesConnState = "disconnected" | "connected";

export interface GogglesStore {
  state: GogglesConnState;
  label?: string;
}

export const gogglesState: GogglesStore = $state({ state: "disconnected" });

/** Ask the user to pick a goggles over WebUSB (needs a click; browsers reject
 *  requestDevice() without a user gesture). On success, updates the store. */
export async function connectGoggles(): Promise<WebAdbDevice> {
  const dev = await WebAdbDevice.connect(true);
  gogglesState.state = "connected";
  gogglesState.label = dev.label;
  return dev;
}

/** Poll for an already-granted goggles. No click required; safe in onMount
 *  and from WebUSB connect/disconnect listeners. */
export async function probeGoggles(): Promise<void> {
  try {
    const d = await grantedAdbDevice();
    if (d) {
      gogglesState.state = "connected";
      gogglesState.label = `USB ${d.serial}`;
    } else {
      gogglesState.state = "disconnected";
      gogglesState.label = undefined;
    }
  } catch {
    gogglesState.state = "disconnected";
    gogglesState.label = undefined;
  }
}

// WebUSB fires these as the OS enumerates the device in/out; refresh on either.
if (typeof navigator !== "undefined" && "usb" in navigator) {
  navigator.usb.addEventListener("connect", () => { void probeGoggles(); });
  navigator.usb.addEventListener("disconnect", () => { void probeGoggles(); });
}
