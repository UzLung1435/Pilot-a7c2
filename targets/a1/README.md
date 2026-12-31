# Sony α1 (ILCE-1), firmware 4.00

CP UIPC v4 target points for the α1, contributed from the
[Abyjon/Sony-A1-Plugin](https://github.com/Abyjon/Sony-A1-Plugin) project
(co-authored-by Abyjon), where they are verified on real hardware.
UIPC v4 itself originates from Pilot; this target records the α1-specific
NOR layout and CP sites so Pilot can support the body natively.

Architecture: AP Cortex-A35 (Linux, AArch64) + CP Cortex-A9 (RTOS, ARM32).
The CP boots from its own OSPI NOR; the Stage-1 UIPC v4 base is installed
by rewriting three 4 KiB NOR sectors (849 bytes total), with readback
verification and automatic rollback. See `cp/uipc_v4/points.json`.

Status: points imported for review; no Pilot DSO build or on-camera
installation from this target yet. AP startup hook (DT_INIT) map TBD.
