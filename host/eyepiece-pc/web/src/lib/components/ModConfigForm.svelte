<script lang="ts">
  import type { ConfigField } from "$lib/mod-config";

  type Value = boolean | string | number;

  interface Props {
    fields: Record<string, ConfigField>;
    values: Record<string, Value>;
    onSave: (values: Record<string, Value>) => Promise<void>;
  }

  let { fields, values, onSave }: Props = $props();

  // intentional: seed once from `values`; parent re-mounts the component when it
  // loads a different mod, so local edits don't need the prop to re-sync.
  // svelte-ignore state_referenced_locally
  let local: Record<string, Value> = $state({ ...values });
  let saving = $state(false);
  let saveStatus: "idle" | "success" | "error" = $state("idle");
  let saveError: string | null = $state(null);
  let liveKeys: string[] = $state([]);
  let liveVersion = $state(0);

  const isDirty: boolean = $derived.by(() => {
    for (const key of Object.keys(fields)) {
      if (String(local[key]) !== String(values[key])) return true;
    }
    return false;
  });

  function buildPayload(keys: string[]): Record<string, Value> {
    const payload: Record<string, Value> = {};
    for (const key of keys) {
      const field = fields[key];
      let v = local[key];
      if (field?.type === "string" && typeof v === "string") v = v.trim().slice(0, 256);
      payload[key] = v;
    }
    return payload;
  }

  async function doSave(payload: Record<string, Value>): Promise<void> {
    saving = true;
    saveStatus = "idle";
    saveError = null;
    try {
      await onSave(payload);
      saveStatus = "success";
      setTimeout(() => { saveStatus = "idle"; }, 2000);
    } catch (e) {
      saveStatus = "error";
      saveError = e instanceof Error ? e.message : String(e);
    } finally {
      saving = false;
    }
  }

  async function handleSubmit(e: SubmitEvent): Promise<void> {
    e.preventDefault();
    await doSave(buildPayload(Object.keys(fields)));
  }

  function setValue(key: string, value: Value): void {
    local[key] = value;
    if (fields[key]?.live) {
      if (!liveKeys.includes(key)) liveKeys = [...liveKeys, key];
      liveVersion++;
    }
  }

  function resetToDefaults(): void {
    for (const [key, field] of Object.entries(fields)) local[key] = field.default;
  }

  $effect(() => {
    void liveVersion;
    if (liveKeys.length === 0) return;
    const timer = setTimeout(() => {
      const keys = [...liveKeys];
      liveKeys = [];
      void doSave(buildPayload(keys));
    }, 300);
    return () => clearTimeout(timer);
  });
</script>

<form class="form" onsubmit={handleSubmit}>
  {#each Object.entries(fields) as [key, field] (key)}
    <div class="row">
      <label class="label" for={key}>{field.label}</label>
      {#if field.help}<span class="help">{field.help}</span>{/if}
      {#if field.type === "bool"}
        <input
          id={key}
          type="checkbox"
          checked={local[key] === true}
          onchange={(e) => setValue(key, (e.currentTarget as HTMLInputElement).checked)}
        />
      {:else if field.type === "string"}
        <input
          id={key}
          type="text"
          value={String(local[key] ?? "")}
          maxlength={256}
          oninput={(e) => setValue(key, (e.currentTarget as HTMLInputElement).value)}
        />
      {:else if field.type === "enum"}
        <select
          id={key}
          value={String(local[key] ?? "")}
          onchange={(e) => setValue(key, (e.currentTarget as HTMLSelectElement).value)}
        >
          {#each field.options ?? [] as opt}
            <option value={opt}>{opt}</option>
          {/each}
        </select>
      {:else if field.type === "int"}
        <div class="int">
          <input
            id={key}
            type="range"
            min={field.min ?? 0}
            max={field.max ?? 100}
            step={field.step ?? 1}
            value={Number(local[key] ?? 0)}
            oninput={(e) => setValue(key, Number((e.currentTarget as HTMLInputElement).value))}
          />
          <span class="readout">{String(local[key] ?? 0)}{field.unit ? " " + field.unit : ""}</span>
        </div>
      {/if}
    </div>
  {/each}

  <div class="footer">
    <button type="button" onclick={resetToDefaults} disabled={!isDirty}>Reset to defaults</button>
    <button type="submit" disabled={saving || !isDirty}>
      {#if saving}Saving…{:else if saveStatus === "success"}Saved{:else}Save{/if}
    </button>
  </div>
  {#if saveError}<p class="err">{saveError}</p>{/if}
</form>

<style>
  .form {
    border: 1px solid #ddd;
    border-radius: 8px;
    padding: 24px;
    background: #fff;
    font-family: system-ui, sans-serif;
    color: #111;
    display: flex;
    flex-direction: column;
    gap: 16px;
    max-width: 600px;
  }
  .row {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .label {
    font-weight: 600;
    font-size: 0.95rem;
  }
  .help {
    font-size: 0.8rem;
    color: #666;
  }
  input[type="text"],
  select {
    padding: 6px 10px;
    font-size: 1rem;
    border: 1px solid #ccc;
    border-radius: 6px;
    width: 100%;
    box-sizing: border-box;
  }
  .int {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  input[type="range"] {
    flex: 1;
    cursor: pointer;
  }
  .readout {
    font-size: 0.9rem;
    color: #666;
    min-width: 44px;
    text-align: right;
  }
  .footer {
    display: flex;
    gap: 10px;
    justify-content: flex-end;
    margin-top: 4px;
  }
  button {
    padding: 6px 14px;
    font-size: 0.9rem;
    border: 1px solid #ddd;
    border-radius: 6px;
    background: #fff;
    color: #111;
    cursor: pointer;
    font-family: inherit;
  }
  button:disabled {
    opacity: 0.5;
    cursor: not-allowed;
  }
  .err {
    color: #c33;
    font-size: 0.85rem;
    margin: 6px 0 0 0;
  }
</style>
