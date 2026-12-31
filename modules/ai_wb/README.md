# Pilot AI WB Module (Experimental)

> **Experimental Integration Shell**  
> This directory only holds the Pilot-side UI/config/lifecycle wrapper and backend contract (`ai_wb_backend.h`). Model backends, target address tables, and platform SDK headers are kept outside the repository.

## Build

Provide a compatible private backend/SDK directory via `AI_WB_PRIVATE_DIR`:

```bash
AI_WB_PRIVATE_DIR=/path/to/private-package \
AI_WB_TARGET=a6700_fw200 \
./build.sh
```

## Localization

The public menu registration provides English (`en`), Simplified Chinese
(`zh`), and German (`de`) captions and choice texts. German metadata is
provided in `config.json`. See [German documentation](README.de.md).

The German entries are ready for a registry provider that supports `de`.
The native MenuUI registry at the base revision exposes only English and
Chinese; this module-only change does not add a system-wide language selector.
Enable German through a compatible future registry provider, not by changing
numeric language IDs manually.

Run the host-only localization check from the repository root:

```bash
bash modules/ai_wb/tests/run_localization.sh
```

This checks captions, enum order, UTF-8 metadata, registration and fallback
using the public registry code. It does not need the private backend, a
cross-compiler, a connected camera or a camera firmware write. The full
target build and on-camera behavior still require the private package and
hardware verification.
