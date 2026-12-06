<script lang="ts" module>
  // Line icons, 24 px grid, 2 px stroke, drawn for this site (no icon font, no requests).
  const PATHS = {
    plug: "M9 2v5M15 2v5M6 7h12v4a6 6 0 0 1-12 0zM12 17v5",
    check: "M5 12.5l4.5 4.5L19 7.5",
    alert: "M12 3.5l9.5 16.5h-19zM12 10v4.5M12 17.6v.1",
    info: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 11v6M12 7.6v.1",
    x: "M6 6l12 12M18 6L6 18",
    play: "M8 5.5v13l10.5-6.5z",
    stop: "M7 7h10v10H7z",
    refresh: "M20 11a8 8 0 0 0-14.5-4.6M4 5v4h4M4 13a8 8 0 0 0 14.5 4.6M20 19v-4h-4",
    reboot: "M21 12a9 9 0 1 1-9-9c2.52 0 4.93 1 6.74 2.74L21 8M21 3v5h-5",
    power: "M12 3v8M7.1 6.3a7.5 7.5 0 1 0 9.8 0",
    shield: "M12 3l8 3v5.5c0 4.8-3.4 8.4-8 9.5-4.6-1.1-8-4.7-8-9.5V6zM8.5 12l2.5 2.5 4.5-5",
    download: "M12 4v11M7 10.5l5 5 5-5M5 20h14",
    upload: "M12 20V9M7 13.5l5-5 5 5M5 4h14",
    clock: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 7.5V12l3 2",
    puzzle: "M10 4.5a2 2 0 0 1 4 0V6h4v4h-1.5a2 2 0 0 0 0 4H18v4h-4v-1.5a2 2 0 0 0-4 0V18H6v-4h1.5a2 2 0 0 0 0-4H6V6h4z",
    settings: "M4 7h10M18 7h2M4 17h4M12 17h8M16 5v4M10 15v4",
    log: "M5 4h14v16H5zM8.5 9h7M8.5 12.5h7M8.5 16h4",
    terminal: "M4 5h16v14H4zM8 10l3 2.5L8 15M13 15h3",
    monitor: "M3.5 5h17v11h-17zM9 20h6M12 16v4",
    image: "M4 5h16v14H4zM4 16l5-5 4 4 2.5-2.5L20 16.5M15.5 9.2v.1",
    sparkle: "M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8zM19 16l.8 2.2L22 19l-2.2.8L19 22l-.8-2.2L16 19l2.2-.8z",
    chip: "M7 7h10v10H7zM10 3v4M14 3v4M10 17v4M14 17v4M3 10h4M3 14h4M17 10h4M17 14h4",
    goggles: "M3 9.5C3 8 4 7 5.5 7h13C20 7 21 8 21 9.5v4c0 2-1.5 3.5-3.5 3.5h-2.2c-1.2 0-2-1.6-3.3-1.6S9.9 17 8.7 17H6.5C4.5 17 3 15.5 3 13.5z",
    unlink: "M9 15l6-6M10.5 6.5l1.8-1.8a4 4 0 0 1 5.7 5.7l-1.8 1.8M13.5 17.5l-1.8 1.8a4 4 0 0 1-5.7-5.7l1.8-1.8M4 4l2 2M20 20l-2-2",
    trash: "M4 7h16M9 7V4.5h6V7M6.5 7l1 13h9l1-13",
    pause: "M8 5.5h3v13H8zM13 5.5h3v13h-3z",
    chevron: "M9 6l6 6-6 6",
    bolt: "M13 3L5 13.5h6L10 21l8-10.5h-6z",
    lock: "M6 11h12v9H6zM8.5 11V8a3.5 3.5 0 0 1 7 0v3",
  } as const;
  export type IconName = keyof typeof PATHS;
</script>

<script lang="ts">
  let { name, size = 20, label }: { name: IconName; size?: number; label?: string } = $props();
</script>

<svg viewBox="0 0 24 24" width={size} height={size} fill="none" stroke="currentColor" stroke-width="2"
  stroke-linecap="round" stroke-linejoin="round" role={label ? "img" : undefined} aria-label={label} aria-hidden={label ? undefined : "true"}>
  <path d={PATHS[name]} />
</svg>
