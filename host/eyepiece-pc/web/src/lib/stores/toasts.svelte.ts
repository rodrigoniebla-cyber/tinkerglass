// Global toast store. Any page imports `pushToast(message, kind?)`;
// the root +layout.svelte renders them stacked top-right and auto-dismisses
// each after 5 s. Runes are only reactive inside a .svelte.ts module.
export type ToastKind = "info" | "error" | "ok";

export interface Toast {
  id: string;
  message: string;
  kind: ToastKind;
}

let nextId = 0;
const _toasts = $state<Toast[]>([]);

/** Current toasts (readonly for consumers; the layout iterates this). */
export function toasts(): Toast[] {
  return _toasts;
}

export function pushToast(message: string, kind: ToastKind = "info"): void {
  const id = String(++nextId);
  _toasts.push({ id, message, kind });
  setTimeout(() => {
    const i = _toasts.findIndex((t) => t.id === id);
    if (i !== -1) _toasts.splice(i, 1);
  }, 5000);
}
