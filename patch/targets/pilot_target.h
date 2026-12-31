/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#ifndef PILOT_PATCH_TARGETS_TARGET_H
#define PILOT_PATCH_TARGETS_TARGET_H

#if defined(PILOT_MODEL_A7C2)
/* Add a7c2_fw201.h here once A7C II boot safe-mode GOT offsets are verified on hardware. */
#elif defined(PILOT_MODEL_FX30)
/* Add fx30 target header here once FX30 boot safe-mode GOT offsets are verified on hardware. */
#else
#include "pilot_a6700_fw200.h"
#endif

#ifndef PILOT_HAS_SAFE_MODE_KEY
#define PILOT_HAS_SAFE_MODE_KEY 0
#endif

#ifndef PILOT_HAS_FSYS_MOUNT_HOOK
#define PILOT_HAS_FSYS_MOUNT_HOOK 0
#endif

#endif
