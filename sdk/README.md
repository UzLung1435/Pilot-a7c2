# Pilot Module SDK

English · [中文](README.zh-CN.md)

Header-only, zero-`PilotApi`-ABI-change utilities for building independent Pilot `.so` modules (licensed under **GPL-3.0-only** with the **Module ABI Exception** in [LICENSE](../LICENSE); see [AGENTS.md](../AGENTS.md) and [NOTICE.md](../NOTICE.md) for attribution requirements).

## Header Overview

| Header | Purpose |
| --- | --- |
| `pilot_sdk.h` | Main config (`PilotConfigSchema`) + optional CP memory service binding (`pilot_sdk_bind` / `pilot_sdk_bind_cp`) |
| `pilot_config.h` / `pilot_compat.h` | Plain-text `key=value` config reader & `PilotApi` struct-size compatibility macros |
| `pilot_mod_util.h` | Camera-agnostic AArch64 AP helpers (`pm_rd_u16`/`32`, I/D-cache, page patching) & `PILOT_MODULE_META(id, ver, caps)` |
| `pilot_ap_hook.h` | Process-wide near-RX trampoline pool (`PILOT_AP_HOOK_HUB_V1`), GOT chaining, & AArch64 `B`/`BL`/`ADRP` helpers |
| `pilot_appfw_state.h` | Target-selected `appFw.so` shooting / AF / movie-rec / playback state reader |
| `pilot_cpmem_alloc.h` | Cross-DSO CP code/state cave allocator (`cp_alloc.lock`) & L2 `RO/X` arena (`sdk->cpmem`) |
| `pilot_pm_hook.h` | Shared WBI suspend/resume lifecycle hub (`PILOT_PM_HUB_V1`) & declarative CP patch auto-reinjection |
| `pilot_general_hook.h` | Shared CP still-capture triple-site hook hub (`MainEnc` / `SCN` / `THM`), ICDT DMA, DMM `0x649`, Global Domain |
| `pilot_media_db.h` | Target-guarded `sidb` / `mpr::Delete` media DB registration helper |
| `pilot_sigma_ui.h` / `pilot_sigma_playback.h` | SigmaUI V1/V2 Live page extension contract, AA drawing ops, and playback tool registration |
| `pilot_ux_layer.h` | Camera-agnostic UX Layer / Canvas overlay registration helpers |
| `pilot_adam_hub.h` / `pilot_adam_runtime.h` | Target-injected Adam NPU shared hook hub & runtime helpers |
| `hardware/*` | Target-injected hardware helpers (`pilot_hardware.h`, Wi-Fi, Wi-Fi Direct, Bluetooth/GATT) |
| `pilot_target_select.h` | Compile-time camera/firmware target selector generated from `sdk/targets/*.json` |
| `targets/` & `cp_targets/` | Camera-specific JSON definitions, generated `pilot_target_*.h` / `cp_target_*.h`, and codegen scripts |

# Pilot SDK configuration

Include `pilot_sdk.h` in a module. Bind once in `pilot_module_init`, before publishing callbacks or starting workers. This is a header-only module helper, not a change to `PilotApi`.

```c
#include "pilot_sdk.h"

struct Settings { int mode; int lcd; };
static PilotSdk sdk_storage;
static const PilotSdk *sdk;
static const PilotConfigInt fields[] = {
    PILOT_CONFIG_INT(struct Settings, mode, 0, 0, 5),
    PILOT_CONFIG_INT(struct Settings, lcd, 1, 0, 1),
};
static const PilotConfigSchema schema =
    PILOT_CONFIG_SCHEMA(struct Settings, fields, 128);

/* In pilot_module_init: sdk = pilot_sdk_bind(&sdk_storage, api); */
static PilotStatus load_settings(struct Settings *settings) {
    return sdk->config->load(sdk->config, "config.txt", settings, &schema);
}
```

Each field must be an `int`. The service reads once, fills defaults for
missing/invalid values, and returns the file status separately. It accepts
LF/CRLF and trailing spaces/tabs after an integer. `save` takes the same
schema, validates values, and writes one complete text payload using the
module's existing file API. Saving replaces the listed file's contents; it
does not preserve comments or unlisted keys and does not add atomic replacement.
The schema's text capacity includes the NUL terminator and may be up to 256
bytes. Config files use plain-text `key=value` lines, not JSON. Existing
modules do not have to opt in or rebuild.

Run the standalone host test from the repository root:

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_config_compat.c -o /tmp/pilot-config-test
/tmp/pilot-config-test
```

# CP Memory Cave Allocator

Header-only cross-DSO CP code & state cave manager built directly on top of `PilotApi->cp_mem` (`read` + `patch`) without modifying `pilot.so`:

- Include `pilot_cpmem_alloc.h` and a generated camera target header (e.g. `cp_targets/cp_target_a6700_fw200.h`) generated from `sdk/cp_targets/*.json` via `python sdk/cp_targets/gen_cp_target.py`.
- Uses intra-DSO `pthread_mutex_t`, cross-DSO `flock("/tmp_wbshd/pilot/cp_alloc.lock")`, and CAS `patch(expected -> new)` headers (`[magic='CPAL', total_size, tag, state]`) to allocate non-overlapping CP code/state blocks across independent modules.
- When allocating in a `.rodata` code cave marked `requires_rodata_unlock`, it automatically clears the ARMv7 MMU L1 `XN` bit once at runtime on the CP side via the target's `uipc_scratch_va` + `trigger_site_va`.

Run the CP allocator tests from the repository root:

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_cpmem_alloc.c -o /tmp/pilot-cpmem-test -pthread
/tmp/pilot-cpmem-test
python sdk/tests/test_rodata_unlock_unicorn.py
```

## Service-style `sdk->cpmem` & CP Heap L2 Alias

Bind a target config with `pilot_sdk_bind_cp(&sdk_storage, api, &kPilotCpTarget_a6700_fw200)` to use both static caves (`sdk->cpmem->cave`) and the CP heap L2 alias arena (`sdk->cpmem->malloc`):

- `sdk->cpmem->cave->alloc / alloc_state / free`: allocate from static code/state caves (same RW/exec VA, suitable for small stubs or 8-byte trampolines).
- `sdk->cpmem->malloc(cpmem, tag, size, &blk)`: on first use, bootstraps a 256 KiB CP `malloc` arena mapped as `RO/X` (`0x62E`) into `L1[0x37]` (`0x037xxxxx`) while keeping the original `0x036xxxxx` heap `XN=1`; subsequent calls carve blocks from the arena and return both `blk.rw_va` (`0x036xxxxx`) and `blk.exec_va` (`0x037xxxxx`).
- `sdk->cpmem->write_code(cpmem, &blk, offset, code, len)`: writes via `blk.rw_va` and flushes CP I-cache/BP (`ICIALLUIS`/`BPIALLIS`).
- `sdk->cpmem->hook_far(cpmem, hook_site_va, orig, with_link, blk.exec_va, tag)`: places an 8-byte `ldr.w pc, [pc, #0]` veneer in a static cave and patches `hook_site_va` to jump to `blk.exec_va`.

# AP Code Patch & Shared Trampoline Pool

Header-only AArch64 AP-side runtime patching and shared near-RX trampoline allocator (`pilot_ap_hook.h`), with zero `PilotApi` ABI changes:

- Process-wide singleton hub via `PILOT_AP_HOOK_HUB_V1` environment pointer so independent `RTLD_LOCAL` modules share one trampoline pool without extra daemon `.so` modules.
- `/proc/self/maps` parser & shared-library base lookup, plus a 3-pass near-RX allocator within +-128 MB branch range (`mmap` hint -> `MAP_FIXED_NOREPLACE` -> ELF `PROT_NONE` alignment gap).
- AArch64 `B`/`BL`/`ADRP` encode/decode, I/D-cache flush, atomic u32 code patch, and RO-data patch helpers.

Run the standalone host test from the repository root:

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_ap_hook.c -o /tmp/pilot-ap-hook-test -pthread
/tmp/pilot-ap-hook-test
```

# Power Management (WBI Suspend/Resume) Lifecycle Hub

Header-only WBI soft power-off / wake coordinator (`pilot_pm_hook.h`) built on top of `pilot_ap_hook.h` and `pilot_target_select.h`, with zero `PilotApi` ABI changes:

- **Layer 1 (Lifecycle Event Bus)**: Acquires a single process-wide hub via `pilot_pm_hub_acquire(api)` (`PILOT_PM_HUB_V1`) and hooks `appFw.so`'s `model_suspend` / `model_resume` callsites once. Synchronous `on_suspend` callbacks run pre-suspend (<1 ms, zero CP/UIPC I/O) to park AP windows, while ONE serialized worker thread waits for AP `engine_manager` + CP UIPC readiness + post-wake settle before invoking `on_resume` handlers in priority order with race-free `pilot_pm_is_interrupted()` epoch checks.
- **Layer 2 (Declarative Static CP Patch Auto-Reinjection)**: Modules with fixed CP byte/LUT spans can call `hub->register_cp_patch_set(hub, &spec)` (or direct `pilot_pm_cp_patch_apply` / `pilot_pm_cp_patch_revert`). On resume, spans are verified in 256 B chunks and only re-injected when CP cold-restarted to stock.

Run the PM hub host test from the repository root:

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_pm_hook.c -o /tmp/pilot-pm-hook-test -pthread
/tmp/pilot-pm-hook-test
```

### Usage snippets

```c
#include "pilot_pm_hook.h"

/* Layer 1: AP + CP custom recovery */
static void on_suspend(uint32_t suspend_count, void *ud) {
    /* < 1 ms synchronous pre-suspend: flip pause flag / park AP hooks (NO CP/UIPC I/O) */
}
static void on_resume(const PilotPmResumeInfo *info, void *ud) {
    if (!info->cp_ready || pilot_pm_is_interrupted(info->hub, info->epoch))
        return;
    /* Wait step & AP/CP readiness already satisfied on shared PM worker */
}

PilotPmHub *pm = pilot_pm_hub_acquire(api);
PilotPmListenerSpec spec = {
    .name = "my_mod", .priority = PILOT_PM_PRIO_DEFAULT,
    .on_suspend = on_suspend, .on_resume = on_resume, .user_data = ctx,
};
int pm_id = pm ? pm->register_listener(pm, &spec) : -1;

/* Layer 2: Declarative static CP spans (auto-verified in 256 B chunks on wake) */
static const PilotPmCpSpan spans[] = {
    { 0x00501234u, stock_bytes, patched_bytes, sizeof(patched_bytes) },
};
PilotPmCpPatchSpec pspec = {
    .name = "my_cp_mod", .api = api, .spans = spans, .span_count = 1u,
    .flags = PILOT_PM_CP_PATCH_ABORT_ON_CONFLICT,
};
int set_id = pm ? pm->register_cp_patch_set(pm, &pspec) : -1;
```

### Adding a new camera / firmware target

1. Add a single target JSON under `sdk/targets/<model>_<fw>.json` (using `a6700_fw200.json` as template), and optionally a CP target JSON under `sdk/cp_targets/<model>_<fw>.json`.
2. Run `python3 sdk/targets/gen_target.py` to regenerate `sdk/targets/pilot_target_<id>.h` and `sdk/pilot_target_select.h`, and `python3 sdk/cp_targets/gen_cp_target.py sdk/cp_targets/<id>.json sdk/cp_targets/cp_target_<id>.h` if CP caves are used.
3. `ap_appfw.pm` (and `engine_state_off` / `engine_mgr_ptr_off`) is optional: targets omitting `"pm"` or builds targeting another `-DPILOT_MODEL_*` compile cleanly with zero warnings (`-Wall -Wextra -Werror`) and `pilot_pm_hub_acquire()` safely reports `suspend_hooked = 0` / `resume_hooked = 0` via `pilot_pm_target_matches_model()` without touching A6700 offsets.

# General CP Still Capture Hook Hub

Header-only CP still pipeline hook coordinator (`pilot_general_hook.h`) sharing ONE CP triple-site hook (`Stage_MainEnc` / `Stage_EncodeJpeg_SCN` / `Stage_EncodeJpeg_THM`), ONE mutually-excluded AP DMM `0x649` pool, unified ICDT DMA (`icdt_copy`), automatic `SCN`/`THM` preview sync (`publish_preview_uyvy`), cross-module KV/locks (`global_*` / `exclusive_*`), and automatic `pilot_pm_hook.h` integration:

- On suspend: `on_pm_suspend` stops 2 ms CP DMA slot polling immediately (zero UIPC traffic during WBI sleep).
- On resume: `on_pm_resume` verifies/re-arms the triple-site hook, restores the CP control line, and resets `run_count` tracking; when `pilot_pm_hook` is unavailable or resume defers recovery, it falls back cleanly to its periodic `PILOT_STILL_HEALTH_TICKS` CP wipe check.

Run the host test from the repository root:

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_general_hook.c -o /tmp/pilot-general-hook-test -pthread
/tmp/pilot-general-hook-test
```

## Module release verification

The Utils and Video Modes build scripts inspect the final AArch64 shared object and print its embedded ID, version, size and SHA-256. Development builds may be newer than the published index.

For a release, update the matching entry in `modules/modules.json` using the build output. Set `PILOT_RELEASE_TAG` to the actual release tag when building, or verify the final asset directly before upload.

```sh
PILOT_RELEASE_TAG=utils-v0.1.2 bash modules/utils/build.sh
python3 tools/verify_module_release.py video_modes build/pilot_video_modes.so --release-tag video-modes-v0.1.5
```

Both release checks require the embedded version, tag, filename, release and download URLs, byte count and SHA-256 to match the index. Verify again after stripping or otherwise changing the binary. Publish the index only once the asset is available.
