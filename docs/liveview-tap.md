# LiveView drone-video tap — progress report

**Status (as of 2026-12-03, session 847ac73c):** DJI's own public LiveView path on Goggles 3 is identified and mapped. Not a DRM bypass. Blocked on finding a shell-callable trigger; moving forward by directly dlopening `libWorkModeLiveview.so`.

Resume this work by catching up on this file + the memory entries under `[[liveview-drone-tap]]`, `[[subagent-model-routing]]`, `[[goggles-hardware-rule]]`.

## What we know

### The sanctioned path
- DJI Goggles 3 firmware exports the Mobile-SDK LiveView feature, same one third-party apps consume to receive decoded drone H.264 over WiFi.
- Nemotron vetted this twice as sanctioned interop, not DRM bypass. The decryption happens inside DJI's RF stack regardless of whether a receiver consumes downstream.

### Artifacts on-device
| What | Where |
|---|---|
| Publisher | `/system/bin/dji_sw_uav` (pid 1261) owns the listen socket |
| Consumer | `/system/bin/dji_sys` via `/system/lib/libWorkModeLiveview.so` |
| State machine | symbols `zv900_sm_app_liveview_on` / `zv900_sm_app_liveview_off` / `app_liveview_sm_controller` in dji_sys |
| C++ API | `dji::LiveviewController::start()` → `_ZN3dji18LiveviewController5startEv` in `/system/bin/dji_media_server` |
| C++ ctor | `_ZN3dji18LiveviewControllerC1ERNSt3__110shared_ptrINS_16MsPublicResourceEEE` — takes `std::shared_ptr<dji::MsPublicResource>` |
| Config queries | `dji::MediaServiceConfig::hasLiveviewController()`, `::supportLiveview()` |
| Socket | `/tmp/liveview_to_wifi` — **SOCK_DGRAM**, listen state, inode 16403 |
| Test-mode trigger | `setprop test.applv.func.on 1` (used by `/system/bin/zv900_app_liveview_test.sh`) |

### What's blocked
- `setprop test.applv.func.on` denied by property_service even in `./tg dev shell --permissive` window (SELinux label on the property, not on the shell context)
- Default `service list` returns 0 services (DJI uses its own hwbinder/vendor-binder context or in-process registration — the `hwservice` binary isn't shipped on-device)
- `pm list packages` empty — DJI runs services directly, not as Android APKs, so no `am start` activity gesture works
- `interconnect_service` is running but doesn't register with default servicemanager
- RC is not connected — may or may not be a precondition for LiveView WiFi feature activation

### What's working
- `/data/uxsock_dump` — tiny C sniffer at `/private/tmp/claude-501/s/341562673876/scratchpad/uxsock_dump.c`, compiled aarch64 dynamic. Connects to the socket OK under `--permissive`, no data because the state machine isn't on.
- NDK installed at `~/Library/Android/sdk/ndk/27.1.12297006`; works via `./tg dev build --only=... --experimental`.
- `./tg install --experimental --mods=...` is the permanent install path (RAM-only `./tg dev push` is wiped by reboot).

## Chosen next move — Option 2 of the three

Write a C bridge that **dlopens `libWorkModeLiveview.so` and/or `dji_media_server`'s exported symbols** and calls `LiveviewController::start()` directly. Same pattern as `mods/pcdisplay/bridge/hwdec.c` uses for `libduml_vcodec.so` + `libduml_hal.so`. This is the established tinkerglass interop pattern.

The complete mod should bundle:
1. **Trigger** — dlopen + dlsym + construct `LiveviewController` + `start()`
2. **Consumer** — connect to `/tmp/liveview_to_wifi` as SOCK_DGRAM client, read datagrams
3. **Forwarder** — pipe datagrams over our tinkerglass USB bulk endpoint (reuse `mods/screencast/bridge/usb_bulk.c` pattern)
4. **Stop path** — call `LiveviewController::stop()` on mod exit

### Dronecast mod scaffolded

Code lives at [mods/dronecast/](../mods/dronecast/) as of 2026-12-03. Builds clean via `./tg dev build --only=dronecast --experimental`.

| File | Role |
|---|---|
| `mod.json` | schema 2, id `dronecast`, `experimental: true`, FW 01.00.1600, menu entry |
| `bridge/bridge.h` | shared header, pixfmt 4 = `DRONECAST_PIXFMT_H264_LIVEVIEW` (screencast owns 1-3) |
| `bridge/dronecast_liveview.c` | dlopen `libWorkModeLiveview.so`, try candidate C entry symbols, return -ENOSYS if none resolve |
| `bridge/dronecast_bridge.c` | main: USB bulk HELO → `liveview_start()` → open SOCK_DGRAM to `/tmp/liveview_to_wifi` → forward datagrams as `FRAM` records |
| `bridge/usb_bulk.c` | verbatim copy of screencast's USB pump |

Runtime args:
- `--once` — exit after first client disconnect
- `--no-liveview` — skip the state-machine trigger (use for first-boot wire-format sniffing when the drone is already streaming)
- `--sock=/path` — override socket path for testing

### What's uncertain and worth confirming on-device next session
- **C entry point for LiveView** — the current `k_start_candidates[]` table in `dronecast_liveview.c` is guesses (`liveview_start`, `startLiveview`, `liveview_on`, `zv900_sm_app_liveview_on`). First thing to do on hardware: `nm -D --defined-only /system/lib/libWorkModeLiveview.so | grep -iE 'live|start|on'` and replace the table with real symbol names. If no C entry exists, fall back to the C++ constructor path (`std::shared_ptr<dji::MsPublicResource>`) — Nemotron ranks that approach (b), UB-prone; (c) a C-callable wrapper is preferred if any exists.
- **Registration handshake** — current code binds an abstract AF_UNIX addr and sends zero-length sendto. If DJI wants a protobuf or TLV subscribe message, the bridge will connect but receive no datagrams. Debug by capturing the first bytes dji_sys sends on its own abstract socket when LiveView is active (strace on dji_sys, or a passive abstract-addr sniffer).
- **Wire format of datagrams** — assumed to be raw H.264 Annex-B per datagram (one NAL or an access unit), pixfmt 4 passed to the PC. Confirm the first few datagrams: if they're length-prefixed, strip the prefix in `dronecast_bridge.c` before calling `send_frame`.
- **Whether `supportLiveview()` returns true without RC paired** — worth checking before `start()`, maybe add `k_support_candidates[]` to `dronecast_liveview.c`.

### First hardware test checklist (when drone is reconnected)
1. `./tg install --experimental --mods=dronecast` — permanent install
2. `./tg dev shell 'nm -D --defined-only /system/lib/libWorkModeLiveview.so' | grep -iE 'live|start' > /tmp/syms.txt` — real symbol list, update `k_start_candidates[]` if needed
3. On a PC: `tg screencast --pixfmt=4 /tmp/dronecast.h264` (new CLI arg path, TBD)
4. In the goggles menu: select "Drone Cast". Watch logs with `./tg logs --mod=dronecast -f`
5. Inspect `/tmp/dronecast.h264` — should be valid H.264 that `ffplay` can decode

### Options rejected or deferred
- **Option 1 (DJI Fly phone app)** — fastest if the user has a phone handy, but requires them to pair over WiFi and request LiveView from Fly. User OK'd option 2+3 instead.
- **Option 3 (MJPEG screencast)** — already shipped, works, but captures composited OSD. User OK'd as fallback if option 2 doesn't land.

## Option B — pre-decoder tap via `duss_wl_recv` (wlvdectap mod)

Hardware probe (2026-12-03, drone disconnected but goggles up) revealed the real pre-decoder surface: `/system/lib64/libOmxWlVdecSource.so` exports a **plain-C API** that opens a wireless-link receive channel and reads the encoded access units before they hit the Hantro decoder. No DRM is involved: this is user-space encoded video, not CAS-protected content. Same dlopen interop pattern as [mods/pcdisplay/bridge/hwdec.c](../mods/pcdisplay/bridge/hwdec.c) and the dronecast scaffold.

### Confirmed on-device artifacts

| Finding | Details |
|---|---|
| Lib | `/system/lib64/libOmxWlVdecSource.so` (135 KB), loaded by `dji_media_server` |
| C exports | `duss_wl_create_channel`, `duss_wl_destroy_channel`, `duss_wl_channel_create_codec`, `duss_wl_channel_destroy_codec`, `duss_wl_set_parm`, `duss_wl_recv_on`, `duss_wl_recv_off`, `duss_wl_recv` |
| Companion libs | `libOmxWlSink.so` (`duss_wl_send`, `liveview_md_enable`, `wlm_data_type`, `wlm_sink_type`, `wlm_tunnel_id`), `libwlm_liveview.so` (`duss_hal_*` DMA + `wlm_obj`), `libduml_fastrtps.so` (FastRTPS DDS — DJI processes pub/sub on standard DDS topics, massive interop surface) |
| Two liveview streams exist | `libWorkModeLiveview.so` strings: `LiveviewObjectMainStream` and `LiveviewObjectSecondary`. Secondary likely feeds WiFi share (and therefore dronecast); MainStream is almost certainly what the goggles display at full res / 60 fps |
| WLM device nodes | `/dev/wlm_shm_sync` listen socket exists (inode 12408) — the wireless-link kernel interface |
| DUSS mailbox bus | `/duss/mb/0xNNNN` abstract-namespace sockets are the DJI IPC mesh. media_server owns `0x1c07`, sys `0x0`/`0x1c01`/`0x1f00`, sdrs_agent `0xe04`, sw_uav `0x1b01`, interconnect `0x1f06`, dji_glasses `0x1c00`/`0x12f2`. `libduml_frwk.so` provides `create_master_rpc_obj` / `create_slave_rpc_obj` and `DJI_Frame_Cap` — the mailbox is RPC, not raw bytes |

### Why this beats dronecast (Option A) for full-res/60fps

- dronecast consumes `/tmp/liveview_to_wifi`, a SOCK_DGRAM published by `dji_sw_uav`. That daemon's whole purpose is "WiFi share" — which uses `LiveviewObjectSecondary` (lower-res / lower-fps by design).
- wlvdectap opens its own WL channel via the same C API `dji_media_server` uses, tapping the MainStream wire bitstream before any share-stream downscale.

### Scaffold shipped

Code at [mods/wlvdectap/](../mods/wlvdectap/). Builds clean via `./tg dev build --only=wlvdectap --experimental`. Shape:

| File | Role |
|---|---|
| `mod.json` | schema 2, id `wlvdectap`, `experimental: true`, FW 01.00.1600, menu entry |
| `bridge/bridge.h` | shared header, pixfmt 5 = `WLVDECTAP_PIXFMT_H264_WL` (screencast 1-3, dronecast 4, wlvdectap 5) |
| `bridge/wlvdectap_duss_wl.c` | dlopen `libOmxWlVdecSource.so`, resolve the 8 `duss_wl_*` symbols, expose a tiny `wl_open/wl_recv/wl_close` C wrapper |
| `bridge/wlvdectap_bridge.c` | main: USB bulk HELO → `wl_open()` → loop `wl_recv()` → `send_frame()` with pixfmt 5 |
| `bridge/usb_bulk.c` | verbatim copy of dronecast's / screencast's USB pump |

### Signatures resolved from disassembly (2026-12-03, no drone attached)

`libduml_frwk.so` (2.5 MB) is the **definer** — libOmxWlVdecSource imports; frwk exports. Pulled `.so` into scratchpad (not the repo) and disassembled the entry points with the NDK's `llvm-objdump`. Decisive instructions:

| Function | Entry-point behaviour | Signature |
|---|---|---|
| `duss_wl_create_channel` | `memcpy(*out, cfg, 0xaa0)` after `malloc(0xb08)` | `int duss_wl_create_channel(const duss_wl_channel_cfg_t *cfg, duss_wl_channel_t **out)` — cfg is **2720 bytes** |
| `duss_wl_channel_create_codec` | call site `x0 = this+0x230 (desc), x1 = *(this+0xcd0) (channel)` | `int duss_wl_channel_create_codec(duss_wl_codec_desc_t *desc, duss_wl_channel_t *channel)` |
| `duss_wl_set_parm` | tail-call vtable[3] with hardcoded `w2 = 0xa8` | `int duss_wl_set_parm(duss_wl_channel_t *channel, const void *parm)` — parm is **168 bytes** |
| `duss_wl_recv` | tail-call vtable[2]; fallback does `usleep(w2 * 1000)` | `int duss_wl_recv(duss_wl_channel_t *channel, duss_wl_frame_t *frame_out, int timeout_ms)` |
| `duss_wl_recv_on` / `_off` | tail-call vtable[8] / vtable[9] with channel only | `int duss_wl_recv_{on,off}(duss_wl_channel_t *channel)` |

The scaffold in `mods/wlvdectap/bridge/wlvdectap_duss_wl.c` now uses these corrected signatures and dlopens `libduml_frwk.so` directly.

### Config is JSON-driven

The 2720-byte `duss_wl_channel_cfg_t` isn't something we hand-build. `libduml_frwk.so` exports a family of `json_to_duss_wl_*` parsers:

- `json_to_duss_wl_prot_type_t`, `json_to_duss_wl_fmt_t`, `json_to_duss_wl_direction_t`, `json_to_duss_wl_open_type_t`, `json_to_duss_wl_prio_t`, `json_to_duss_wl_lte_type_t`, `json_to_duss_wl_codec_enc_mode_t`, `json_to_duss_wl_codec_err_prot_t`, `json_to_duss_wl_latency_pri_t`, `json_to_duss_wl_quality_pri_t`, `json_to_duss_wl_lte_stream_role_t`, `json_to_duss_wl_venc_link_mode_t`, `json_to_duss_wl_gdr_mode_t`, `json_to_duss_wl_fmt_t`, …
- Plus callback setters `json_to_duss_wl_frame_full_cb`, `json_to_duss_wl_frame_empty_cb`, `json_to_duss_wl_codec_error_status_cb`, `json_to_duss_wl_codec_format_change_cb`.

The actual channel configs live on-device:
- `/system/etc/wlm_cfg.json` (27 KB) — module config. Keys: `common`, `ability_nego`, `rm_ctrl`, `power_ctrl`, `event_cb`, `dev_mgr`, `agt_mgr`, `msg_filter`, `event_track`, `lk_state`, `ds_master`, `data_fwd`, `link_sw`, `msg_dispatch`, `cmd_fusion`, `adaptive_mode`, `share_info`, `test`, `wl_manager_library`. Includes host IDs (`libwlm_module_id: 0x0e07`, `sdrs_agent_host_id: 0x0e04`, `usb_agent_host_id: 0x1c01`), abilities (`support_dual_chnl_video`, `hybrid_liveview`, `liveview_mode_switch`, `tunnel_forward`) and the full link-mode matrix.
- `/system/etc/latency_first_lvpipe.json` (7 KB) — low-latency liveview pipe parameters.

First-hardware action: find the entry point that loads wlm_cfg.json (probably `wlm_init` / `libwlm_load_config` / a method in `libduml_frwk`'s `create_slave_rpc_obj` / `create_master_rpc_obj` family); build the cfg struct through it rather than from scratch.

### Still unknown and needing hardware

1. **The JSON-to-cfg entry point.** The `json_to_duss_wl_*` helpers handle individual fields; there must be a top-level loader (e.g. `duss_wl_cfg_from_json_file`, `wlm_load_cfg`). Find with a `strings` grep + a disassembly of whichever process reads `/system/etc/wlm_cfg.json` first.
2. **MainStream vs Secondary selection.** `libWorkModeLiveview.so` strings show `LiveviewObjectMainStream` and `LiveviewObjectSecondary`. The selection almost certainly lives in `wlm_cfg.json` under one of `share_info`, `link_sw`, or `adaptive_mode`. Drone-attached test: run LiveView, dump the actual cfg struct dji_media_server built (ptrace peek, or a small LD_PRELOAD shim that logs the cfg arg at create_channel).
3. **Single-subscriber?** If the channel is exclusive, opening ours fails `-EBUSY` or black-screens the goggles. Launch with `--no-start` once implemented to probe before taking over.
4. **Access-unit framing.** `duss_wl_recv` fills a `duss_wl_frame_t` struct — at least ~42 KB per the fallback write offset in its disassembly. The encoded-data pointer + length live somewhere in that struct; map it on the first successful recv.

### First hardware pass (drone reconnected + wlvdectap installed)

```sh
./tg install --experimental --mods=wlvdectap
# then in the goggles menu, launch "WL Vdec Tap"
./tg logs --mod=wlvdectap -f
# on the PC:
tg screencast --pixfmt=5 /tmp/wl.h264
ffprobe /tmp/wl.h264  # should show real width/height/fps/bitrate
```

Red flags to watch: `wl_open=-EBUSY` (channel exclusive), `wl_recv=-ENOSYS` (signature mismatch locking out the dlsym), or the goggles display going black (we took media_server's channel). Any of those → tune the args and retry; if none work, fall back to dronecast (Option A) and live with the share-stream resolution.

## For Nemotron / future sessions

- Memory: [[liveview-drone-tap]] carries the standing status and the end-of-every-response reminder rule.
- Pattern to copy: [mods/pcdisplay/bridge/hwdec.c](../mods/pcdisplay/bridge/hwdec.c) and [mods/pcdisplay/bridge/dispout.c](../mods/pcdisplay/bridge/dispout.c)
- USB output pattern: [mods/screencast/bridge/usb_bulk.c](../mods/screencast/bridge/usb_bulk.c)
- Sniffer source (reference): `/private/tmp/claude-501/s/341562673876/scratchpad/uxsock_dump.c`
- Attribution rule: commits trailer `Co-Authored-By: Claude Opus 4.7 <noreply@anthropic.com>` regardless of which subagent model produced the code.
- Push target: `tinkerglass-fork tinkerglass/main-review` only. Never `origin`, `tinkerglass`, `upstream`.

## Nemotron chat continuation

The ongoing Nemotron conversation about this is `continuation_id: 54223b92-d70f-4f2a-ab60-43beb0e6bffc`. Reuse it to preserve context (socket probing, DLNA analysis, FakeSink refusal, final sanctioned-path verdict). The `mcp__ccr-subagents__chat` tool with `model: "nemotron"` is the entry point.
