// Screen Cast's network defaults (mod.json `config`), for `tg screencast --host` and `--discover`.
import manifest from "../mod.json" with { type: "json" };

const c = manifest.config;
export const DEFAULTS = { port: Number(c.port.default), discoveryPort: Number(c.discovery_port.default) };
