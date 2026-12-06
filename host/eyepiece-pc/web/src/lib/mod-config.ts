// Re-export the mod manifest types from host/core so the eyepiece-pc web
// bundle renders per-mod settings against the same ConfigField shape the CLI
// and tgd use. Keep this file a pure re-export — no transforms.
export type {
  ConfigField,
  Manifest,
  MenuEntry,
  DataSlot,
} from "../../../../core/src/manifest.ts";
