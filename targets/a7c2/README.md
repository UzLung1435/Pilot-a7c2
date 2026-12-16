# Sony A7 C II (ILCE-7CM2), firmware 2.01

This target extracts the AP startup map from the A7 C II port. `patch.json` uses the upstream `pilot.patch-map.v1` format. It pins the stock `appFw.so` size, SHA-256, and expected bytes. No Sony firmware, generated binaries, or maps for modified firmware variants are included.

## Build the Pilot DSO

From the repository root, with an AArch64 GCC toolchain and a matching target sysroot:

```sh
PILOT_SYSROOT=/path/to/target-sysroot \
PILOT_CC=aarch64-linux-gnu-gcc \
PILOT_MODEL=a7c2 \
  bash patch/build_pilot_dso.sh
```

The local output defaults to `build/pilot_a7c2.so`. This target uses 4 KiB ELF segment alignment to reduce linker padding. The map retains the historical on-camera path `/usr/lib/pilot.so`; the model is identified by the `pilot_a7c2_*` exports, not by that filename.

## Scope and validation

This is an AP target for review, not a camera installation guide. A matching stock image was verified offline: all four original windows and the resulting image SHA-256 match. The DSO was cross-built, but boot, installation, and rollback on a physical camera were not tested from this branch. The downstream CP patch and model-specific modules are outside this change.
