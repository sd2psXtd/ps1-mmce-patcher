/* SPDX-License-Identifier: MIT
 *
 * Resident stub declarations.
 *
 * PV2_STUB(Name, symbol) next to a C function declares that it serves the
 * libcd function Name (an enum pv2_libcd_name suffix, families/libcd_names.h):
 * the launcher retargets every call site of the detected Name to symbol.
 * Place it beside the definition of the public symbol, under the same
 * preprocessor conditions that make the variant serve that name.
 *
 * PV2_STUB_PRIO(Name, symbol, priority): when two sources compiled into one
 * variant serve the same name with different symbols, the higher priority
 * wins (the stream variant's callbacks over the v2_sdk.c state wrappers).
 * Equal priorities with different symbols stop the build. The same name and
 * symbol declared twice (a PoC function and its v2 wrapper of the same name)
 * is one declaration.
 *
 * The macros expand to nothing in the build. payload/build.py collects them
 * from a preprocessor pass with PV2_STUB_SCAN defined (same flags and renames
 * as the compile), so the hook table always matches the compiled code. The
 * symbol is stringified, so build renames (-Dcd_init=poc_cd_init) do not
 * apply to it: it names the public entry point after linking.
 */
#ifndef PV2_STUB_H
#define PV2_STUB_H
/* Stringified in the outer macros: an argument passed on to another macro
 * is expanded first, renames included. */
#ifdef PV2_STUB_SCAN
#define PV2_STUB_DECL(name, symbol_text, priority) @pv2_stub name symbol_text priority @
#else
#define PV2_STUB_DECL(name, symbol_text, priority)
#endif
#define PV2_STUB_PRIO(name, symbol, priority) PV2_STUB_DECL(name, #symbol, priority)
#define PV2_STUB(name, symbol) PV2_STUB_DECL(name, #symbol, 0)
#endif
