# Patcher v2 guest diagnostic support

This directory contains the guarded commit used by the launcher to apply a
validated `patcher_v2/plan.h` patch plan, its host tests, and the libcd
diagnostic (`libcd/`, built around a user-supplied original EXE at build time;
its outputs contain game code and must not be committed).

## Commit sequence

`p2_guarded_commit` delegates plan structure, duplicate/overlap checks, address
bounds, dependencies and initial preimages to `patch_plan_validate`. It validates
again with interrupts disabled, applies only a `PATCH_OK` plan, verifies all
stored words, flushes the instruction cache, and records the exact applied plan.
`PATCH_ALREADY_APPLIED` is an idempotent no-op. The caller must still establish
that the module image is writable and execution is gated; validation is not an
ownership proof.

For a PS1 target, wire the callbacks to a short COP0 Status save/disable and
verbatim Status restore pair, and the BIOS A0 function 0x44 cache flush. The
existing resident code uses the A0/44 trampoline in
`ps1-bios-mmce/bios_patch_builder/target/common/boot.S`; the diagnostic uses
equivalent MIPS-I callbacks. The interrupt-disabled interval includes plan
revalidation, guarded writes, readback verification, cache flush, and record
publication. Any failure after a write calls a non-returning fatal callback;
the helper deliberately leaves interrupts disabled and cannot resume a partial
patch.

## Tests

Run `python3 patcher_v2/diagnostic/test_guarded_commit.py` for the host checks.
