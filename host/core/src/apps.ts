// Starting a mod's app (an entry of the goggles' More menu) from a host: core.menu picks up
// run/menu/launch.req and starts the app exactly as a tap does, in the UI's SELinux domain and
// environment (an app started from the ADB shell runs as `su`, with the shell's).
import { device, devPath } from "./contract.ts";
import { shq, sleep, type Device } from "./device.ts";

/** Start the app of menu entry or mod `name` with `args` after the entry's own. Resolves once
 *  core.menu has taken the request; throws when no session picks it up. */
export async function launchApp(dev: Device, name: string, args: string[] = [], timeoutMs = 2000): Promise<void> {
  if (!/^[A-Za-z0-9._-]+$/.test(name)) throw new Error(`not an app name: ${name}`);
  const req = devPath("run", device.files.launch_req);
  const line = [name, ...args].join(" ");
  if (/[\n\r]/.test(line)) throw new Error("app arguments contain a line break");
  // written aside and renamed: core.menu never reads half a request
  await dev.sh(`printf '%s\\n' ${shq(line)} > ${shq(`${req}.tmp`)} && mv -f ${shq(`${req}.tmp`)} ${shq(req)}`);
  const end = Date.now() + timeoutMs;
  while (Date.now() < end) {
    await sleep(100);
    if ((await dev.sh(`[ -e ${shq(req)} ]`)).code !== 0) return;
  }
  await dev.sh(`rm -f ${shq(req)}`);
  throw new Error("the mods are not running (nothing took the launch request): start them first (tg start, or the web app)");
}
