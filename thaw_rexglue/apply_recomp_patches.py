#!/usr/bin/env python3
"""Idempotent post-codegen patcher for THAW ReXGlue generated C++ files.

Applies all THAW-specific hooks & fixes (save safety, GPU ring buffer sizing,
worker idle backoff, fence spin elision, VdSwap pacing, CTextMan pool expansion,
and 512-track custom soundtrack hooks) by matching unique function/label anchors
across generated/default/thaw_recomp.*.cpp.

Because patches are matched by unique PPC address labels rather than shard
filenames or line numbers, this script works deterministically on any fresh
`rexglue codegen` output and never modifies already-patched files (preserving
timestamps for fast incremental CMake builds).
"""

from __future__ import annotations

import sys
from pathlib import Path


# Each patch entry:
#   name: human-readable ID
#   anchor: substring that uniquely identifies the target shard file
#   marker: substring present ONLY after the patch is applied (idempotency check)
#   decls: list of top-of-file declarations/includes to ensure exist (after #include "thaw_funcs.*.h")
#   replacements: list of (old_snippet, new_snippet) pairs to apply inside that shard
PATCHES = [
    # 1. XamContentDelete hook (save safety)
    {
        "name": "hook_XamContentDelete",
        "anchor": "DEFINE_REX_FUNC(sub_822DBC68)",
        "marker": "ThawHook_XamContentDelete(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DBC68) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c14\n"
                "\t__imp__XamContentDelete(ctx, base);\n"
                "\treturn;\n"
                "}",
                'extern "C" void ThawHook_XamContentDelete(PPCContext& ctx, uint8_t* base);\n\n'
                "DEFINE_REX_FUNC(sub_822DBC68) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c14\n"
                "\tThawHook_XamContentDelete(ctx, base);\n"
                "\treturn;\n"
                "}",
            ),
        ],
    },
    # 2. GPU command ring buffer expansion (loc_822EBD24..loc_822EBD60)
    {
        "name": "ring_buffer_expansion",
        "anchor": "loc_822EBD48:",
        "marker": "ctx.r24.s64 = 16777216;",
        "decls": [],
        "replacements": [
            (
                "\t// ori r27,r27,32768\n"
                "\tctx.r27.u64 = ctx.r27.u64 | 32768;\n"
                "loc_822EBD48:\n"
                "\t// cmplwi cr6,r24,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r24.u32, 0, ctx.xer);\n"
                "\t// bne cr6,0x822ebd54\n"
                "\tif (!ctx.cr6.eq) goto loc_822EBD54;\n"
                "\t// lis r24,32\n"
                "\tctx.r24.s64 = 2097152;\n"
                "loc_822EBD54:\n"
                "\t// cmplwi cr6,r11,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);\n"
                "\t// bne cr6,0x822ebd60\n"
                "\tif (!ctx.cr6.eq) goto loc_822EBD60;\n"
                "\t// li r11,32\n"
                "\tctx.r11.s64 = 32;",
                "\t// ori r27,r27,32768\n"
                "\tctx.r27.u64 = 524288;\n"
                "loc_822EBD48:\n"
                "\t// cmplwi cr6,r24,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r24.u32, 0, ctx.xer);\n"
                "\t// bne cr6,0x822ebd54\n"
                "\tif (!ctx.cr6.eq) goto loc_822EBD54;\n"
                "\t// lis r24,32\n"
                "\tctx.r24.s64 = 16777216;\n"
                "loc_822EBD54:\n"
                "\t// cmplwi cr6,r11,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);\n"
                "\t// bne cr6,0x822ebd60\n"
                "\tif (!ctx.cr6.eq) goto loc_822EBD60;\n"
                "\t// li r11,32\n"
                "\tctx.r11.s64 = 128;",
            ),
        ],
    },
    # 3. Music probe sub_820C30C0 + ClearAllTrackFlags (512 tracks)
    {
        "name": "music_sub_820C30C0",
        "anchor": "DEFINE_REX_FUNC(sub_820C30C0)",
        "marker": "Thaw_ClearAllTrackFlags(",
        "decls": ['extern "C" void Thaw_ClearAllTrackFlags(uint32_t playlist_idx);'],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C30C0) {",
                'extern "C" void ThawProbe_sub_820C30C0(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_820C30C0_real);\n"
                "DEFINE_REX_FUNC(sub_820C30C0) {\n"
                "\tThawProbe_sub_820C30C0(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_820C30C0_real) {",
            ),
            (
                "\t// std r10,3232(r11)\n"
                "\tREX_STORE_U64(ctx.r11.u32 + 3232, ctx.r10.u64);\n"
                "\t// blr \n"
                "\treturn;",
                "\t// std r10,3232(r11)\n"
                "\tREX_STORE_U64(ctx.r11.u32 + 3232, ctx.r10.u64);\n"
                "\t// Expanded 512-track support: clear host forbidden & played flags >= 128\n"
                "\tThaw_ClearAllTrackFlags(ctx.r11.u32 >= 0x825508C8 ? 1 : 0);\n"
                "\t// blr \n"
                "\treturn;",
            ),
        ],
    },
    # 4. Music playlist 1 + 512-track sequencer (loc_820C57BC .. loc_820C5A50)
    {
        "name": "music_sequencer_512_part1",
        "anchor": "loc_820C587C:",
        "marker": "Thaw_IsTrackForbidden(ctx.r29.u32 >= 0x825508C8 ? 1 : 0, ctx.r11.u32, base)",
        "decls": [
            'extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);',
            'extern "C" uint32_t Thaw_IsTrackForbidden(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base);',
            'extern "C" uint32_t Thaw_IsTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base);',
            'extern "C" void Thaw_MarkTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, uint8_t* base);',
            'extern "C" void Thaw_ClearPlayedFlags(uint32_t playlist_idx);',
        ],
        "replacements": [
            (
                "\t// li r4,0\n"
                "\tctx.r4.s64 = 0;\n"
                "\t// add r3,r11,r10\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r10.u64;\n"
                "loc_820C57EC:",
                "\t// li r4,0\n"
                "\tctx.r4.s64 = 0;\n"
                "\t// Route B (§95): Redirect track name (playlist 1) to allocated buffer\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(1) + ctx.r11.u64;\n"
                "loc_820C57EC:",
            ),
            (
                "loc_820C587C:\n"
                "\t// addi r7,r11,-64\n"
                "\tctx.r7.s64 = ctx.r11.s64 + -64;\n"
                "\t// ld r6,3216(r29)\n"
                "\tctx.r6.u64 = REX_LOAD_U64(ctx.r29.u32 + 3216);\n"
                "\t// extsw r7,r7\n"
                "\tctx.r7.s64 = ctx.r7.s32;\n"
                "\t// sld r7,r25,r7\n"
                "\tctx.r7.u64 = ctx.r7.u8 & 0x40 ? 0 : (ctx.r25.u64 << (ctx.r7.u8 & 0x7F));\n"
                "\t// and r7,r7,r6\n"
                "\tctx.r7.u64 = ctx.r7.u64 & ctx.r6.u64;\n"
                "\t// cmpldi cr6,r7,0\n"
                "\tctx.cr6.compare<uint64_t>(ctx.r7.u64, 0, ctx.xer);\n"
                "\t// bne cr6,0x820c58a8\n"
                "\tif (!ctx.cr6.eq) goto loc_820C58A8;",
                "loc_820C587C:\n"
                "\t// Expanded 512-track support: check forbidden flag for track_idx >= 64\n"
                "\tif (Thaw_IsTrackForbidden(ctx.r29.u32 >= 0x825508C8 ? 1 : 0, ctx.r11.u32, base)) goto loc_820C58A8;",
            ),
            (
                "\t// std r24,3232(r29)\n"
                "\tREX_STORE_U64(ctx.r29.u32 + 3232, ctx.r24.u64);\n"
                "\t// stw r11,20(r31)\n"
                "\tREX_STORE_U32(ctx.r31.u32 + 20, ctx.r11.u32);",
                "\t// std r24,3232(r29)\n"
                "\tREX_STORE_U64(ctx.r29.u32 + 3232, ctx.r24.u64);\n"
                "\t// Expanded 512-track support: clear host played flags >= 128\n"
                "\tThaw_ClearPlayedFlags(ctx.r29.u32 >= 0x825508C8 ? 1 : 0);\n"
                "\t// stw r11,20(r31)\n"
                "\tREX_STORE_U32(ctx.r31.u32 + 20, ctx.r11.u32);",
            ),
            (
                "loc_820C59D0:\n"
                "\t// addi r11,r30,-64\n"
                "\tctx.r11.s64 = ctx.r30.s64 + -64;\n"
                "\t// ld r7,3216(r29)\n"
                "\tctx.r7.u64 = REX_LOAD_U64(ctx.r29.u32 + 3216);\n"
                "\t// extsw r11,r11\n"
                "\tctx.r11.s64 = ctx.r11.s32;\n"
                "\t// sld r11,r25,r11\n"
                "\tctx.r11.u64 = ctx.r11.u8 & 0x40 ? 0 : (ctx.r25.u64 << (ctx.r11.u8 & 0x7F));\n"
                "\t// and r7,r7,r11\n"
                "\tctx.r7.u64 = ctx.r7.u64 & ctx.r11.u64;\n"
                "\t// cmpldi cr6,r7,0\n"
                "\tctx.cr6.compare<uint64_t>(ctx.r7.u64, 0, ctx.xer);\n"
                "\t// bne cr6,0x820c5a04\n"
                "\tif (!ctx.cr6.eq) goto loc_820C5A04;\n"
                "\t// cmpwi cr6,r30,64\n"
                "\tctx.cr6.compare<int32_t>(ctx.r30.s32, 64, ctx.xer);\n"
                "\t// blt cr6,0x820c5a04\n"
                "\tif (ctx.cr6.lt) goto loc_820C5A04;\n"
                "\t// ld r7,3232(r29)\n"
                "\tctx.r7.u64 = REX_LOAD_U64(ctx.r29.u32 + 3232);\n"
                "\t// and r11,r7,r11\n"
                "\tctx.r11.u64 = ctx.r7.u64 & ctx.r11.u64;\n"
                "\t// cmpldi cr6,r11,0\n"
                "\tctx.cr6.compare<uint64_t>(ctx.r11.u64, 0, ctx.xer);\n"
                "\t// beq cr6,0x820c5a30\n"
                "\tif (ctx.cr6.eq) goto loc_820C5A30;",
                "loc_820C59D0:\n"
                "\t// Expanded 512-track support: check forbidden & played flags for track_idx >= 64\n"
                "\tif (ctx.r30.s32 < 64) goto loc_820C5A04;\n"
                "\tif (Thaw_IsTrackForbidden(ctx.r29.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base)) goto loc_820C5A04;\n"
                "\tif (!Thaw_IsTrackPlayed(ctx.r29.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base)) goto loc_820C5A30;",
            ),
            (
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// add r3,r11,r29\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r29.u64;\n"
                "\t// ld r11,3224(r29)",
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// Route B (§95): Redirect track name to allocated buffer\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(ctx.r29.u32 >= 0x825508C8 ? 1 : 0) + ctx.r11.u64;\n"
                "\t// ld r11,3224(r29)",
            ),
            (
                "loc_820C5A30:\n"
                "\t// addi r11,r30,-64\n"
                "\tctx.r11.s64 = ctx.r30.s64 + -64;\n"
                "\t// extsw r10,r11\n"
                "\tctx.r10.s64 = ctx.r11.s32;\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// add r3,r11,r29\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r29.u64;\n"
                "\t// sld r11,r25,r10\n"
                "\tctx.r11.u64 = ctx.r10.u8 & 0x40 ? 0 : (ctx.r25.u64 << (ctx.r10.u8 & 0x7F));\n"
                "\t// ld r10,3232(r29)\n"
                "\tctx.r10.u64 = REX_LOAD_U64(ctx.r29.u32 + 3232);\n"
                "\t// or r11,r11,r10\n"
                "\tctx.r11.u64 = ctx.r11.u64 | ctx.r10.u64;\n"
                "\t// std r11,3232(r29)\n"
                "\tREX_STORE_U64(ctx.r29.u32 + 3232, ctx.r11.u64);",
                "loc_820C5A30:\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// Route B (§95): Redirect track name to allocated buffer (>=64)\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(ctx.r29.u32 >= 0x825508C8 ? 1 : 0) + ctx.r11.u64;\n"
                "\t// Expanded 512-track support: mark played\n"
                "\tThaw_MarkTrackPlayed(ctx.r29.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base);",
            ),
        ],
    },
    # 5. Nx::CTextMan pool expansion (sub_8218F9B0)
    {
        "name": "ctext_pool_expansion",
        "anchor": "DEFINE_REX_FUNC(sub_8218F9B0)",
        "marker": "[CTEXT POOL]",
        "decls": ["#include <cstdio>"],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_8218F9B0) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tuint32_t ea{};\n"
                "\t// mflr r12\n"
                "\tctx.r12.u64 = ctx.lr;\n"
                "\t// bl 0x824d484c\n"
                "\tctx.lr = 0x8218F9B8;\n"
                "\t__savegprlr_29(ctx, base);\n"
                "\t// stwu r1,-112(r1)\n"
                "\tea = -112 + ctx.r1.u32;\n"
                "\tREX_STORE_U32(ea, ctx.r1.u32);\n"
                "\tctx.r1.u32 = ea;\n"
                "\t// cmplwi cr6,r3,0",
                "DEFINE_REX_FUNC(sub_8218F9B0) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tuint32_t ea{};\n"
                "\t// mflr r12\n"
                "\tctx.r12.u64 = ctx.lr;\n"
                "\t// bl 0x824d484c\n"
                "\tctx.lr = 0x8218F9B8;\n"
                "\t__savegprlr_29(ctx, base);\n"
                "\t// stwu r1,-112(r1)\n"
                "\tea = -112 + ctx.r1.u32;\n"
                "\tREX_STORE_U32(ea, ctx.r1.u32);\n"
                "\tctx.r1.u32 = ea;\n"
                "\t// v2 §119: Expand Nx::CTextMan fixed pool so 512-track radio menu doesn't exhaust sp_free_text_list\n"
                "\tif (ctx.r3.u32 > 0 && ctx.r3.u32 < 1024) {\n"
                '\t\tstd::printf("[CTEXT POOL] Vanilla count=%u -> forcing minimum 1024\\n", ctx.r3.u32);\n'
                "\t\tstd::fflush(stdout);\n"
                "\t\tctx.r3.u64 = 1024;\n"
                "\t} else {\n"
                '\t\tstd::printf("[CTEXT POOL] Vanilla count=%u (unchanged)\\n", ctx.r3.u32);\n'
                "\t\tstd::fflush(stdout);\n"
                "\t}\n"
                "\t// cmplwi cr6,r3,0",
            ),
        ],
    },
    # 6. Music linear scan redirect (loc_820C544C)
    {
        "name": "music_linear_scan",
        "anchor": "loc_820C544C:",
        "marker": "ctx.r30.u64 = Thaw_GetTrackNameBase(ctx.r27.u32);",
        "decls": ['extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);'],
        "replacements": [
            (
                "\t// ble cr6,0x820c5490\n"
                "\tif (!ctx.cr6.gt) goto loc_820C5490;\n"
                "\t// mr r30,r31\n"
                "\tctx.r30.u64 = ctx.r31.u64;\n"
                "loc_820C544C:",
                "\t// ble cr6,0x820c5490\n"
                "\tif (!ctx.cr6.gt) goto loc_820C5490;\n"
                "\t// Route B (§95): Redirect track name linear scan to allocated buffer\n"
                "\tctx.r30.u64 = Thaw_GetTrackNameBase(ctx.r27.u32);\n"
                "loc_820C544C:",
            ),
        ],
    },
    # 7. E2D8 frame tracer (sub_8218E2D8)
    {
        "name": "trace_sub_8218E2D8",
        "anchor": "DEFINE_REX_FUNC(sub_8218E2D8)",
        "marker": "ThawTraceE2d8(0);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_8218E2D8) {\n"
                "\tREX_FUNC_PROLOGUE();",
                'extern "C" void ThawTraceE2d8(int sec);\n\n'
                "DEFINE_REX_FUNC(sub_8218E2D8) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tThawTraceE2d8(0);",
            ),
            (
                "loc_8218E578:\n"
                "\t// lbz r11,12637(r31)",
                "loc_8218E578:\n"
                "\tThawTraceE2d8(1);\n"
                "\t// lbz r11,12637(r31)",
            ),
            (
                "loc_8218E9EC:\n"
                "\t// li r9,1",
                "loc_8218E9EC:\n"
                "\tThawTraceE2d8(2);\n"
                "\t// li r9,1",
            ),
            (
                "\t// b 0x824d4860\n"
                "\t__restgprlr_14(ctx, base);\n"
                "\treturn;\n"
                "}",
                "\t// b 0x824d4860\n"
                "\t__restgprlr_14(ctx, base);\n"
                "\tThawTraceE2d8(3);\n"
                "\treturn;\n"
                "}",
            ),
        ],
    },
    # 8. Music track name read redirect (loc_820C33CC)
    {
        "name": "music_track_name_read",
        "anchor": "loc_820C33CC:",
        "marker": "ctx.r11.u64 = Thaw_GetTrackNameBase(ctx.r4.u32) + ctx.r9.u64;",
        "decls": ['extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);'],
        "replacements": [
            (
                "\t// addi r11,r11,-1000\n"
                "\tctx.r11.s64 = ctx.r11.s64 + -1000;\n"
                "\t// add r11,r10,r11\n"
                "\tctx.r11.u64 = ctx.r10.u64 + ctx.r11.u64;\n"
                "\t// mr r10,r11",
                "\t// addi r11,r11,-1000\n"
                "\tctx.r11.s64 = ctx.r11.s64 + -1000;\n"
                "\t// Route B (§95): Redirect track name read to allocated buffer\n"
                "\tctx.r11.u64 = Thaw_GetTrackNameBase(ctx.r4.u32) + ctx.r9.u64;\n"
                "\t// mr r10,r11",
            ),
        ],
    },
    # 9. Music probe GetArraySize (sub_82114F08)
    {
        "name": "music_GetArraySize",
        "anchor": "DEFINE_REX_FUNC(sub_82114F08)",
        "marker": "ThawProbe_GetArraySize(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_82114F08) {",
                'extern "C" void ThawProbe_GetArraySize(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_82114F08_real);\n"
                "DEFINE_REX_FUNC(sub_82114F08) {\n"
                "\tThawProbe_GetArraySize(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_82114F08_real) {",
            ),
        ],
    },
    # 10. NtReadFile hook (sub_822DAF20)
    {
        "name": "hook_NtReadFile",
        "anchor": "DEFINE_REX_FUNC(sub_822DAF20)",
        "marker": "ThawHook_NtReadFile(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DAF20) {",
                'extern "C" void ThawHook_NtReadFile(PPCContext& ctx, uint8_t* base);\n'
                "DEFINE_REX_FUNC(sub_822DAF20) {",
            ),
            (
                "\tctx.lr = 0x822DAF98;\n"
                "\t__imp__NtReadFile(ctx, base);",
                "\tctx.lr = 0x822DAF98;\n"
                "\tThawHook_NtReadFile(ctx, base);",
            ),
            (
                "\tctx.lr = 0x822DB000;\n"
                "\t__imp__NtReadFile(ctx, base);",
                "\tctx.lr = 0x822DB000;\n"
                "\tThawHook_NtReadFile(ctx, base);",
            ),
        ],
    },
    # 11. VdSwap hook (sub_822E64C0)
    {
        "name": "hook_VdSwap",
        "anchor": "DEFINE_REX_FUNC(sub_822E64C0)",
        "marker": "ThawHook_VdSwap(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822E64C0) {",
                'extern "C" void ThawHook_VdSwap(PPCContext& ctx, uint8_t* base);\n'
                "DEFINE_REX_FUNC(sub_822E64C0) {",
            ),
            (
                "\tctx.lr = 0x822E6648;\n"
                "\t__imp__VdSwap(ctx, base);",
                "\tctx.lr = 0x822E6648;\n"
                "\tThawHook_VdSwap(ctx, base);",
            ),
        ],
    },
    # 12. Music sub_820C2F30 (AddMusicTrack internal + buffer redirects)
    {
        "name": "music_sub_820C2F30",
        "anchor": "DEFINE_REX_FUNC(sub_820C2F30)",
        "marker": "ThawProbe_sub_820C2F30(ctx, base);",
        "decls": [
            'extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);',
            'extern "C" uint32_t Thaw_GetTitlesGuestAddr();',
        ],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C2F30) {",
                'extern "C" void ThawProbe_sub_820C2F30(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_820C2F30_real);\n"
                "DEFINE_REX_FUNC(sub_820C2F30) {\n"
                "\tThawProbe_sub_820C2F30(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_820C2F30_real) {",
            ),
            (
                "\t// lwz r10,3200(r29)\n"
                "\tctx.r10.u64 = REX_LOAD_U32(ctx.r29.u32 + 3200);\n"
                "\t// cmpwi cr6,r10,80\n"
                "\tctx.cr6.compare<int32_t>(ctx.r10.s32, 80, ctx.xer);\n"
                "\t// bge cr6,0x820c30b8\n"
                "\tif (!ctx.cr6.lt) goto loc_820C30B8;\n"
                "\t// mulli r10,r10,40\n"
                "\tctx.r10.s64 = static_cast<int64_t>(ctx.r10.u64 * static_cast<uint64_t>(40));\n"
                "\t// add r30,r10,r29\n"
                "\tctx.r30.u64 = ctx.r10.u64 + ctx.r29.u64;",
                "\t// lwz r10,3200(r29)\n"
                "\tctx.r10.u64 = REX_LOAD_U32(ctx.r29.u32 + 3200);\n"
                "\t// cmpwi cr6,r10,128\n"
                "\tctx.cr6.compare<int32_t>(ctx.r10.s32, 128, ctx.xer);\n"
                "\t// bge cr6,0x820c30b8\n"
                "\tif (!ctx.cr6.lt) goto loc_820C30B8;\n"
                "\t// mulli r10,r10,40\n"
                "\tctx.r10.s64 = static_cast<int64_t>(ctx.r10.u64 * static_cast<uint64_t>(40));\n"
                "\t// Route B (§95): Redirect track name write to allocated buffer\n"
                "\tctx.r30.u64 = Thaw_GetTrackNameBase(ctx.r8.u32) + ctx.r10.u64;",
            ),
            (
                "\t// cmplwi cr6,r4,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r4.u32, 0, ctx.xer);\n"
                "\t// addi r11,r11,5496\n"
                "\tctx.r11.s64 = ctx.r11.s64 + 5496;",
                "\t// cmplwi cr6,r4,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r4.u32, 0, ctx.xer);\n"
                "\t// Route B (§95): Redirect title buffer to allocated buffer\n"
                "\tctx.r11.s64 = Thaw_GetTitlesGuestAddr();",
            ),
        ],
    },
    # 13. Music AddMusicTrack CFunc (sub_821198F0)
    {
        "name": "music_AddMusicTrackCFunc",
        "anchor": "DEFINE_REX_FUNC(sub_821198F0)",
        "marker": "ThawProbe_AddMusicTrackCFunc(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_821198F0) {",
                'extern "C" void ThawProbe_AddMusicTrackCFunc(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_821198F0_real);\n"
                "DEFINE_REX_FUNC(sub_821198F0) {\n"
                "\tThawProbe_AddMusicTrackCFunc(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_821198F0_real) {",
            ),
        ],
    },
    # 14. Music probe sub_820C4D68
    {
        "name": "music_sub_820C4D68",
        "anchor": "DEFINE_REX_FUNC(sub_820C4D68)",
        "marker": "ThawProbe_sub_820C4D68(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C4D68) {",
                'extern "C" void ThawProbe_sub_820C4D68(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_820C4D68_real);\n"
                "DEFINE_REX_FUNC(sub_820C4D68) {\n"
                "\tThawProbe_sub_820C4D68(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_820C4D68_real) {",
            ),
        ],
    },
    # 15. Worker idle backoff (sub_82088548 / loc_82088570)
    {
        "name": "worker_idle_backoff",
        "anchor": "DEFINE_REX_FUNC(sub_82088548)",
        "marker": "ThawWorkerIdlePause();",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_82088548) {",
                'extern "C" void ThawWorkerIdlePause();\n'
                "DEFINE_REX_FUNC(sub_82088548) {",
            ),
            (
                "\t// beq 0x82088570\n"
                "\tif (ctx.cr0.eq) goto loc_82088570;",
                "\t// beq 0x82088570 (idle worker backoff)\n"
                "\tif (ctx.cr0.eq) {\n"
                "\t\tThawWorkerIdlePause();\n"
                "\t\tgoto loc_82088570;\n"
                "\t}",
            ),
        ],
    },
    # 16. Music probe sub_820C7590
    {
        "name": "music_sub_820C7590",
        "anchor": "DEFINE_REX_FUNC(sub_820C7590)",
        "marker": "ThawProbe_sub_820C7590(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C7590) {",
                'extern "C" void ThawProbe_sub_820C7590(PPCContext& ctx, uint8_t* base);\n'
                "DECLARE_REX_FUNC(sub_820C7590_real);\n"
                "DEFINE_REX_FUNC(sub_820C7590) {\n"
                "\tThawProbe_sub_820C7590(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_820C7590_real) {",
            ),
        ],
    },
    # 17. Music track hash redirect (loc_820C32B0)
    {
        "name": "music_track_hash_redirect",
        "anchor": "loc_820C32B0:",
        "marker": "Thaw_GetTrackNameBase(ctx.r30.u32 != 0 ? 1 : 0) + (ctx.r29.u64 * 40);",
        "decls": ['extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);'],
        "replacements": [
            (
                "\t// mr r31,r3\n"
                "\tctx.r31.u64 = ctx.r3.u64;\n"
                "\t// add r3,r11,r10\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r10.u64;\n"
                "\t// bl 0x8209c4b0\n"
                "\tctx.lr = 0x820C32FC;",
                "\t// mr r31,r3\n"
                "\tctx.r31.u64 = ctx.r3.u64;\n"
                "\t// Route B (§95): Redirect track name hashing to allocated buffer\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(ctx.r30.u32 != 0 ? 1 : 0) + (ctx.r29.u64 * 40);\n"
                "\t// bl 0x8209c4b0\n"
                "\tctx.lr = 0x820C32FC;",
            ),
        ],
    },
    # 18. Music probe sub_820C83D0 (EOF detection)
    {
        "name": "music_sub_820C83D0",
        "anchor": "DEFINE_REX_FUNC(sub_820C83D0)",
        "marker": "ThawProbe_sub_820C83D0(ctx, base, ctrl_ptr);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C83D0) {\n"
                "\tREX_FUNC_PROLOGUE();",
                'extern "C" void ThawProbe_sub_820C83D0(PPCContext& ctx, uint8_t* base, uint32_t ctrl_ptr);\n'
                "DEFINE_REX_FUNC(sub_820C83D0) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tuint32_t ctrl_ptr = ctx.r3.u32;",
            ),
            (
                "\t// beqlr cr6\n"
                "\tif (ctx.cr6.eq) return;\n"
                "loc_820C83EC:",
                "\t// beqlr cr6\n"
                "\tif (ctx.cr6.eq) {\n"
                "\t\tThawProbe_sub_820C83D0(ctx, base, ctrl_ptr);\n"
                "\t\treturn;\n"
                "\t}\n"
                "loc_820C83EC:",
            ),
        ],
    },
    # 19. XMAInitializeContext hook (sub_824AE7E8)
    {
        "name": "hook_XMAInitializeContext",
        "anchor": "DEFINE_REX_FUNC(sub_824AE7E8)",
        "marker": "ThawProbe_XMAInitializeContext(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_824AE7E8) {",
                'extern "C" void ThawProbe_XMAInitializeContext(PPCContext& ctx, uint8_t* base);\n'
                "DEFINE_REX_FUNC(sub_824AE7E8) {",
            ),
            (
                "\tctx.lr = 0x824AECB0;\n"
                "\t__imp__XMAInitializeContext(ctx, base);",
                "\tctx.lr = 0x824AECB0;\n"
                "\tThawProbe_XMAInitializeContext(ctx, base);",
            ),
        ],
    },
    # 20. Frame trace sub_820BFE10
    {
        "name": "trace_sub_820BFE10",
        "anchor": "DEFINE_REX_FUNC(sub_820BFE10)",
        "marker": "ThawTraceBfe10(0);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820BFE10) {",
                'extern "C" void ThawTraceBfe10(int step);\n\n'
                "DEFINE_REX_FUNC(sub_820BFE10) {",
            ),
            (
                "loc_820BFE34:\n"
                "\t// lwz r11,196(r31)",
                "loc_820BFE34:\n"
                "\tThawTraceBfe10(0);\n"
                "\t// lwz r11,196(r31)",
            ),
            (
                "\tctx.lr = 0x820BFE6C;\n"
                "\tsub_820E8CC8(ctx, base);",
                "\tctx.lr = 0x820BFE6C;\n"
                "\tsub_820E8CC8(ctx, base);\n"
                "\tThawTraceBfe10(1);",
            ),
            (
                "\tctx.lr = 0x820BFE88;\n"
                "\tsub_820B4560(ctx, base);\n"
                "\t// bl 0x82156c50\n"
                "\tctx.lr = 0x820BFE8C;\n"
                "\tsub_82156C50(ctx, base);\n"
                "\t// bl 0x82206288\n"
                "\tctx.lr = 0x820BFE90;\n"
                "\tsub_82206288(ctx, base);\n"
                "\t// bl 0x82156c28\n"
                "\tctx.lr = 0x820BFE94;\n"
                "\tsub_82156C28(ctx, base);\n"
                "\t// bl 0x822d8aa8\n"
                "\tctx.lr = 0x820BFE98;\n"
                "\tsub_822D8AA8(ctx, base);",
                "\tctx.lr = 0x820BFE88;\n"
                "\tsub_820B4560(ctx, base);\n"
                "\tThawTraceBfe10(2);\n"
                "\t// bl 0x82156c50\n"
                "\tctx.lr = 0x820BFE8C;\n"
                "\tsub_82156C50(ctx, base);\n"
                "\tThawTraceBfe10(3);\n"
                "\t// bl 0x82206288\n"
                "\tctx.lr = 0x820BFE90;\n"
                "\tsub_82206288(ctx, base);\n"
                "\tThawTraceBfe10(4);\n"
                "\t// bl 0x82156c28\n"
                "\tctx.lr = 0x820BFE94;\n"
                "\tsub_82156C28(ctx, base);\n"
                "\tThawTraceBfe10(5);\n"
                "\t// bl 0x822d8aa8\n"
                "\tctx.lr = 0x820BFE98;\n"
                "\tsub_822D8AA8(ctx, base);\n"
                "\tThawTraceBfe10(6);",
            ),
        ],
    },
    # 21. Music probe sub_820C6F68
    {
        "name": "music_sub_820C6F68",
        "anchor": "DEFINE_REX_FUNC(sub_820C6F68)",
        "marker": "ThawProbe_sub_820C6F68(ctx, base, ctx.r3.u32);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_820C6F68) {\n"
                "\tREX_FUNC_PROLOGUE();",
                'extern "C" void ThawProbe_sub_820C6F68(PPCContext& ctx, uint8_t* base, uint32_t slot_ptr);\n'
                "DEFINE_REX_FUNC(sub_820C6F68) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tThawProbe_sub_820C6F68(ctx, base, ctx.r3.u32);",
            ),
        ],
    },
    # 22. NtOpenFile hook #1 (sub_822DB490)
    {
        "name": "hook_NtOpenFile_1",
        "anchor": "DEFINE_REX_FUNC(sub_822DB490)",
        "marker": "ctx.lr = 0x822DB4E0;\n\tThawHook_NtOpenFile(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DB490) {",
                'extern "C" void ThawHook_NtOpenFile(PPCContext& ctx, uint8_t* base);\n'
                "DEFINE_REX_FUNC(sub_822DB490) {",
            ),
            (
                "\tctx.lr = 0x822DB4E0;\n"
                "\t__imp__NtOpenFile(ctx, base);",
                "\tctx.lr = 0x822DB4E0;\n"
                "\tThawHook_NtOpenFile(ctx, base);",
            ),
        ],
    },
    # 23. NtOpenFile hook #2 (sub_822DC440)
    {
        "name": "hook_NtOpenFile_2",
        "anchor": "DEFINE_REX_FUNC(sub_822DC440)",
        "marker": "ctx.lr = 0x822DC52C;\n\tThawHook_NtOpenFile(ctx, base);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DC440) {",
                'extern "C" void ThawHook_NtOpenFile(PPCContext& ctx, uint8_t* base);\n'
                "DEFINE_REX_FUNC(sub_822DC440) {",
            ),
            (
                "\tctx.lr = 0x822DC52C;\n"
                "\t__imp__NtOpenFile(ctx, base);",
                "\tctx.lr = 0x822DC52C;\n"
                "\tThawHook_NtOpenFile(ctx, base);",
            ),
        ],
    },
    # 24. Music 512-track sequencer part 2 (loc_820C55A8 .. loc_820C56D0)
    {
        "name": "music_sequencer_512_part2",
        "anchor": "loc_820C55A8:",
        "marker": "Thaw_IsTrackForbidden(ctx.r31.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base)",
        "decls": [
            'extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);',
            'extern "C" uint32_t Thaw_IsTrackForbidden(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base);',
            'extern "C" uint32_t Thaw_IsTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base);',
            'extern "C" void Thaw_MarkTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, uint8_t* base);',
            'extern "C" void Thaw_ClearPlayedFlags(uint32_t playlist_idx);',
        ],
        "replacements": [
            (
                "loc_820C55A8:\n"
                "\t// addi r11,r30,-64\n"
                "\tctx.r11.s64 = ctx.r30.s64 + -64;\n"
                "\t// ld r9,3216(r31)\n"
                "\tctx.r9.u64 = REX_LOAD_U64(ctx.r31.u32 + 3216);\n"
                "\t// extsw r11,r11\n"
                "\tctx.r11.s64 = ctx.r11.s32;\n"
                "\t// sld r11,r28,r11\n"
                "\tctx.r11.u64 = ctx.r11.u8 & 0x40 ? 0 : (ctx.r28.u64 << (ctx.r11.u8 & 0x7F));\n"
                "\t// and r9,r9,r11\n"
                "\tctx.r9.u64 = ctx.r9.u64 & ctx.r11.u64;\n"
                "\t// cmpldi cr6,r9,0\n"
                "\tctx.cr6.compare<uint64_t>(ctx.r9.u64, 0, ctx.xer);\n"
                "\t// bne cr6,0x820c55dc\n"
                "\tif (!ctx.cr6.eq) goto loc_820C55DC;\n"
                "\t// cmpwi cr6,r30,64\n"
                "\tctx.cr6.compare<int32_t>(ctx.r30.s32, 64, ctx.xer);\n"
                "\t// blt cr6,0x820c55dc\n"
                "\tif (ctx.cr6.lt) goto loc_820C55DC;\n"
                "\t// ld r9,3232(r31)\n"
                "\tctx.r9.u64 = REX_LOAD_U64(ctx.r31.u32 + 3232);\n"
                "\t// and r11,r9,r11\n"
                "\tctx.r11.u64 = ctx.r9.u64 & ctx.r11.u64;\n"
                "\t// cmpldi cr6,r11,0\n"
                "\tctx.cr6.compare<uint64_t>(ctx.r11.u64, 0, ctx.xer);\n"
                "\t// beq cr6,0x820c56d0\n"
                "\tif (ctx.cr6.eq) goto loc_820C56D0;",
                "loc_820C55A8:\n"
                "\t// Expanded 512-track support: check forbidden & played flags for track_idx >= 64\n"
                "\tif (ctx.r30.s32 < 64) goto loc_820C55DC;\n"
                "\tif (Thaw_IsTrackForbidden(ctx.r31.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base)) goto loc_820C55DC;\n"
                "\tif (!Thaw_IsTrackPlayed(ctx.r31.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base)) goto loc_820C56D0;",
            ),
            (
                "\t// std r27,3232(r31)\n"
                "\tREX_STORE_U64(ctx.r31.u32 + 3232, ctx.r27.u64);\n"
                "loc_820C55F4:",
                "\t// std r27,3232(r31)\n"
                "\tREX_STORE_U64(ctx.r31.u32 + 3232, ctx.r27.u64);\n"
                "\t// Expanded 512-track support: clear host played flags >= 128\n"
                "\tThaw_ClearPlayedFlags(ctx.r31.u32 >= 0x825508C8 ? 1 : 0);\n"
                "loc_820C55F4:",
            ),
            (
                "loc_820C55FC:\n"
                "\t// extsw r10,r30\n"
                "\tctx.r10.s64 = ctx.r30.s32;\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// add r3,r11,r31\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r31.u64;",
                "loc_820C55FC:\n"
                "\t// extsw r10,r30\n"
                "\tctx.r10.s64 = ctx.r30.s32;\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// Route B (§95): Redirect track name to allocated buffer\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(ctx.r31.u32 >= 0x825508C8 ? 1 : 0) + ctx.r11.u64;",
            ),
            (
                "loc_820C56D0:\n"
                "\t// addi r11,r30,-64\n"
                "\tctx.r11.s64 = ctx.r30.s64 + -64;\n"
                "\t// extsw r10,r11\n"
                "\tctx.r10.s64 = ctx.r11.s32;\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// add r3,r11,r31\n"
                "\tctx.r3.u64 = ctx.r11.u64 + ctx.r31.u64;\n"
                "\t// sld r11,r28,r10\n"
                "\tctx.r11.u64 = ctx.r10.u8 & 0x40 ? 0 : (ctx.r28.u64 << (ctx.r10.u8 & 0x7F));\n"
                "\t// ld r10,3232(r31)\n"
                "\tctx.r10.u64 = REX_LOAD_U64(ctx.r31.u32 + 3232);\n"
                "\t// or r11,r11,r10\n"
                "\tctx.r11.u64 = ctx.r11.u64 | ctx.r10.u64;\n"
                "\t// std r11,3232(r31)\n"
                "\tREX_STORE_U64(ctx.r31.u32 + 3232, ctx.r11.u64);",
                "loc_820C56D0:\n"
                "\t// mulli r11,r30,40\n"
                "\tctx.r11.s64 = static_cast<int64_t>(ctx.r30.u64 * static_cast<uint64_t>(40));\n"
                "\t// Route B (§95): Redirect track name to allocated buffer (>=64)\n"
                "\tctx.r3.u64 = Thaw_GetTrackNameBase(ctx.r31.u32 >= 0x825508C8 ? 1 : 0) + ctx.r11.u64;\n"
                "\t// Expanded 512-track support: mark played\n"
                "\tThaw_MarkTrackPlayed(ctx.r31.u32 >= 0x825508C8 ? 1 : 0, ctx.r30.u32, base);",
            ),
        ],
    },
    # 25. Geometry trace sub_82156C50
    {
        "name": "trace_sub_82156C50",
        "anchor": "DEFINE_REX_FUNC(sub_82156C50)",
        "marker": "ThawTraceGeom(0);",
        "decls": [],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_82156C50) {",
                'extern "C" void ThawTraceGeom(int step);\n\n'
                "DEFINE_REX_FUNC(sub_82156C50) {",
            ),
            (
                "\tctx.lr = 0x82156C60;\n"
                "\tsub_8216FF90(ctx, base);\n"
                "\t// bl 0x82172078\n"
                "\tctx.lr = 0x82156C64;\n"
                "\tsub_82172078(ctx, base);\n"
                "\t// bl 0x82173fa8\n"
                "\tctx.lr = 0x82156C68;\n"
                "\tsub_82173FA8(ctx, base);\n"
                "\t// bl 0x82171b40\n"
                "\tctx.lr = 0x82156C6C;\n"
                "\tsub_82171B40(ctx, base);\n"
                "\t// bl 0x8215dd38\n"
                "\tctx.lr = 0x82156C70;\n"
                "\tsub_8215DD38(ctx, base);\n"
                "\t// bl 0x8218e2d8\n"
                "\tctx.lr = 0x82156C74;\n"
                "\tsub_8218E2D8(ctx, base);",
                "\tThawTraceGeom(0);\n"
                "\tctx.lr = 0x82156C60;\n"
                "\tsub_8216FF90(ctx, base);\n"
                "\tThawTraceGeom(1);\n"
                "\t// bl 0x82172078\n"
                "\tctx.lr = 0x82156C64;\n"
                "\tsub_82172078(ctx, base);\n"
                "\tThawTraceGeom(2);\n"
                "\t// bl 0x82173fa8\n"
                "\tctx.lr = 0x82156C68;\n"
                "\tsub_82173FA8(ctx, base);\n"
                "\tThawTraceGeom(3);\n"
                "\t// bl 0x82171b40\n"
                "\tctx.lr = 0x82156C6C;\n"
                "\tsub_82171B40(ctx, base);\n"
                "\tThawTraceGeom(4);\n"
                "\t// bl 0x8215dd38\n"
                "\tctx.lr = 0x82156C70;\n"
                "\tsub_8215DD38(ctx, base);\n"
                "\tThawTraceGeom(5);\n"
                "\t// bl 0x8218e2d8\n"
                "\tctx.lr = 0x82156C74;\n"
                "\tsub_8218E2D8(ctx, base);\n"
                "\tThawTraceGeom(6);",
            ),
        ],
    },
    # 26. Fence busy-wait elision (loc_822EA404)
    {
        "name": "fence_busy_wait_elision",
        "anchor": "loc_822EA404:",
        "marker": "Elided busy-wait:",
        "decls": [],
        "replacements": [
            (
                "loc_822EA404:\n"
                "\t// db16cyc \n"
                "\t// lwz r11,80(r1)\n"
                "\tctx.r11.u64 = REX_LOAD_U32(ctx.r1.u32 + 80);\n"
                "\t// addi r11,r11,-1\n"
                "\tctx.r11.s64 = ctx.r11.s64 + -1;\n"
                "\t// stw r11,80(r1)\n"
                "\tREX_STORE_U32(ctx.r1.u32 + 80, ctx.r11.u32);\n"
                "\t// lwz r11,80(r1)\n"
                "\tctx.r11.u64 = REX_LOAD_U32(ctx.r1.u32 + 80);\n"
                "\t// cmplwi cr6,r11,0\n"
                "\tctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);\n"
                "\t// bne cr6,0x822ea404\n"
                "\tif (!ctx.cr6.eq) goto loc_822EA404;",
                "loc_822EA404:\n"
                "\t// Elided busy-wait: 100 memory round-trips replaced by CPU pause\n"
                "\tctx.r11.s64 = 0;\n"
                "\tREX_STORE_U32(ctx.r1.u32 + 80, 0);\n"
                "\tctx.cr6.compare<uint32_t>(0, 0, ctx.xer);\n"
                "\tfor (int _p = 0; _p < 24; ++_p) { __builtin_ia32_pause(); }",
            ),
        ],
    },
    # 27. GPU fence wait hook (sub_822FB5C8 -> ThawHook_GpuFenceWait)
    {
        "name": "hook_gpu_fence_wait",
        "anchor": "DEFINE_REX_FUNC(sub_822FB5C8)",
        "marker": "ThawHook_GpuFenceWait(ctx, base);",
        "decls": [
            'extern "C" void ThawHook_GpuFenceWait(PPCContext& ctx, uint8_t* base);',
            "DECLARE_REX_FUNC(sub_822FB5C8_real);",
        ],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822FB5C8) {",
                "DEFINE_REX_FUNC(sub_822FB5C8) {\n"
                "\tThawHook_GpuFenceWait(ctx, base);\n"
                "}\n\n"
                "DEFINE_REX_FUNC(sub_822FB5C8_real) {",
            ),
        ],
    },
    # 28. XamContentCreateEnumerator hook (sub_822DBC80)
    {
        "name": "hook_xam_content_create_enumerator",
        "anchor": "DEFINE_REX_FUNC(sub_822DBC80)",
        "marker": "ThawHook_XamContentCreateEnumerator(ctx, base);",
        "decls": ['extern "C" void ThawHook_XamContentCreateEnumerator(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DBC80) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c44\n"
                "\t__imp__XamContentCreateEnumerator(ctx, base);",
                "DEFINE_REX_FUNC(sub_822DBC80) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c44\n"
                "\tThawHook_XamContentCreateEnumerator(ctx, base);",
            ),
        ],
    },
    # 29. XamContentClose hook (sub_822DBC70)
    {
        "name": "hook_xam_content_close",
        "anchor": "DEFINE_REX_FUNC(sub_822DBC70)",
        "marker": "ThawHook_XamContentClose(ctx, base);",
        "decls": ['extern "C" void ThawHook_XamContentClose(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DBC70) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c24\n"
                "\t__imp__XamContentClose(ctx, base);",
                "DEFINE_REX_FUNC(sub_822DBC70) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c24\n"
                "\tThawHook_XamContentClose(ctx, base);",
            ),
        ],
    },
    # 30. Menu pause hook (sub_82088208 -> ThawCheckPause)
    {
        "name": "hook_thaw_check_pause",
        "anchor": "DEFINE_REX_FUNC(sub_82088208)",
        "marker": "ThawCheckPause();",
        "decls": ['extern "C" void ThawCheckPause();'],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_82088208) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tuint32_t ea{};",
                "DEFINE_REX_FUNC(sub_82088208) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\tThawCheckPause();\n"
                "\tuint32_t ea{};",
            ),
        ],
    },
    # 31. XamEnumerate hook (sub_822DA960)
    {
        "name": "hook_xam_enumerate",
        "anchor": "DEFINE_REX_FUNC(sub_822DA960)",
        "marker": "ThawHook_XamEnumerate(ctx, base);",
        "decls": ['extern "C" void ThawHook_XamEnumerate(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "\t// b 0x824f6bb4\n"
                "\t__imp__XamEnumerate(ctx, base);",
                "\t// b 0x824f6bb4\n"
                "\tThawHook_XamEnumerate(ctx, base);",
            ),
        ],
    },
    # 32. NtWriteFile hook (sub_822DB548)
    {
        "name": "hook_nt_write_file",
        "anchor": "DEFINE_REX_FUNC(sub_822DB548)",
        "marker": "ThawHook_NtWriteFile(ctx, base);",
        "decls": ['extern "C" void ThawHook_NtWriteFile(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "\tctx.lr = 0x822DB5BC;\n"
                "\t__imp__NtWriteFile(ctx, base);",
                "\tctx.lr = 0x822DB5BC;\n"
                "\tThawHook_NtWriteFile(ctx, base);",
            ),
            (
                "\tctx.lr = 0x822DB608;\n"
                "\t__imp__NtWriteFile(ctx, base);",
                "\tctx.lr = 0x822DB608;\n"
                "\tThawHook_NtWriteFile(ctx, base);",
            ),
        ],
    },
    # 33. XamContentSetThumbnail hook (sub_822DBC78)
    {
        "name": "hook_xam_content_set_thumbnail",
        "anchor": "DEFINE_REX_FUNC(sub_822DBC78)",
        "marker": "ThawHook_XamContentSetThumbnail(ctx, base);",
        "decls": ['extern "C" void ThawHook_XamContentSetThumbnail(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "DEFINE_REX_FUNC(sub_822DBC78) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c34\n"
                "\t__imp__XamContentSetThumbnail(ctx, base);",
                "DEFINE_REX_FUNC(sub_822DBC78) {\n"
                "\tREX_FUNC_PROLOGUE();\n"
                "\t// b 0x824f6c34\n"
                "\tThawHook_XamContentSetThumbnail(ctx, base);",
            ),
        ],
    },
    # 34. NtCreateFile hook #1 (sub_822DAA28)
    {
        "name": "hook_nt_create_file_1",
        "anchor": "DEFINE_REX_FUNC(sub_822DAA28)",
        "marker": "ctx.lr = 0x822DAA88;\n\tThawHook_NtCreateFile(ctx, base);",
        "decls": ['extern "C" void ThawHook_NtCreateFile(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "\tctx.lr = 0x822DAA88;\n"
                "\t__imp__NtCreateFile(ctx, base);",
                "\tctx.lr = 0x822DAA88;\n"
                "\tThawHook_NtCreateFile(ctx, base);",
            ),
        ],
    },
    # 35. XamContentCreate hook (sub_822DBC48)
    {
        "name": "hook_xam_content_create",
        "anchor": "DEFINE_REX_FUNC(sub_822DBC48)",
        "marker": "ThawHook_XamContentCreate(ctx, base);",
        "decls": ['extern "C" void ThawHook_XamContentCreate(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "\t// b 0x824f6c04\n"
                "\t__imp__XamContentCreate(ctx, base);",
                "\t// b 0x824f6c04\n"
                "\tThawHook_XamContentCreate(ctx, base);",
            ),
        ],
    },
    # 36. NtCreateFile hook #2 (sub_822DB0F0)
    {
        "name": "hook_nt_create_file_2",
        "anchor": "DEFINE_REX_FUNC(sub_822DB0F0)",
        "marker": "ctx.lr = 0x822DB244;\n\tThawHook_NtCreateFile(ctx, base);",
        "decls": ['extern "C" void ThawHook_NtCreateFile(PPCContext& ctx, uint8_t* base);'],
        "replacements": [
            (
                "\tctx.lr = 0x822DB244;\n"
                "\t__imp__NtCreateFile(ctx, base);",
                "\tctx.lr = 0x822DB244;\n"
                "\tThawHook_NtCreateFile(ctx, base);",
            ),
        ],
    },
    # 37. Live Object/NPC Suspend Distance Multiplier (CSuspendComponent::UpdateAll)
    {
        "name": "suspend_distance_scale",
        "anchor": "DEFINE_REX_FUNC(sub_82100330) {",
        "marker": "ThawGetDrawDistSqScale()",
        "decls": ['extern "C" float ThawGetDrawDistSqScale();'],
        "replacements": [
            (
                "\t// lfs f13,32(r31)\n"
                "\tctx.fpscr.disableFlushMode();\n"
                "\ttemp.u32 = REX_LOAD_U32(ctx.r31.u32 + 32);\n"
                "\tctx.f13.f64 = double(temp.f32);",
                "\t// lfs f13,32(r31)\n"
                "\tctx.fpscr.disableFlushMode();\n"
                "\ttemp.u32 = REX_LOAD_U32(ctx.r31.u32 + 32);\n"
                "\tctx.f13.f64 = double(temp.f32) * double(ThawGetDrawDistSqScale());",
            ),
        ],
    },
    # 38. Live Object/NPC Model Visibility LOD Distance Multiplier (CSuspendComponent::CheckModelActive)
    {
        "name": "model_lod_distance_scale",
        "anchor": "DEFINE_REX_FUNC(sub_82100118) {",
        "marker": "ThawGetDrawDistSqScale()",
        "decls": ['extern "C" float ThawGetDrawDistSqScale();'],
        "replacements": [
            (
                "\t// lfs f0,56(r29)\n"
                "\tctx.fpscr.disableFlushMode();\n"
                "\ttemp.u32 = REX_LOAD_U32(ctx.r29.u32 + 56);\n"
                "\tctx.f0.f64 = double(temp.f32);\n"
                "\t// fmuls f0,f0,f0\n"
                "\tctx.f0.f64 = double(float(ctx.f0.f64 * ctx.f0.f64));",
                "\t// lfs f0,56(r29)\n"
                "\tctx.fpscr.disableFlushMode();\n"
                "\ttemp.u32 = REX_LOAD_U32(ctx.r29.u32 + 56);\n"
                "\tctx.f0.f64 = double(temp.f32);\n"
                "\t// fmuls f0,f0,f0\n"
                "\tctx.f0.f64 = double(float(ctx.f0.f64 * ctx.f0.f64)) * double(ThawGetDrawDistSqScale());",
            ),
        ],
    },
]


def ensure_decls(text: str, decls: list[str]) -> str:
    if not decls:
        return text
    missing = [d for d in decls if d not in text]
    if not missing:
        return text
    lines = text.splitlines(keepends=True)
    if not lines:
        return text
    # Insert right after line 0 (#include "thaw_funcs.N.h")
    insert_block = "\n" + "\n".join(missing) + "\n"
    return lines[0] + insert_block + "".join(lines[1:])


def apply_all(gen_dir: Path) -> int:
    shards = sorted(gen_dir.glob("thaw_recomp.*.cpp"))
    if not shards:
        print(f"[apply_recomp_patches] ERROR: no thaw_recomp.*.cpp found in {gen_dir}", file=sys.stderr)
        return 1

    cache: dict[Path, str] = {p: p.read_text(encoding="utf-8") for p in shards}
    dirty: set[Path] = set()
    applied = 0
    already = 0

    for patch in PATCHES:
        name = patch["name"]
        anchor = patch["anchor"]
        marker = patch["marker"]
        matches = [p for p, txt in cache.items() if anchor in txt]
        if len(matches) != 1:
            print(
                f"[apply_recomp_patches] ERROR: patch '{name}' anchor '{anchor}' matched {len(matches)} files",
                file=sys.stderr,
            )
            return 1
        target = matches[0]
        txt = cache[target]
        if marker in txt:
            already += 1
            continue

        new_txt = ensure_decls(txt, patch["decls"])
        for old, new in patch["replacements"]:
            if old not in new_txt:
                print(
                    f"[apply_recomp_patches] ERROR: patch '{name}' snippet not found in {target.name}",
                    file=sys.stderr,
                )
                return 1
            new_txt = new_txt.replace(old, new, 1)

        if marker not in new_txt:
            print(f"[apply_recomp_patches] ERROR: patch '{name}' marker missing after apply", file=sys.stderr)
            return 1

        cache[target] = new_txt
        dirty.add(target)
        applied += 1

    for p in sorted(dirty):
        p.write_text(cache[p], encoding="utf-8")

    print(
        f"[apply_recomp_patches] OK: {len(PATCHES)} patches verified "
        f"({applied} applied, {already} already present, {len(dirty)} files written)."
    )
    return 0


if __name__ == "__main__":
    default_dir = Path(__file__).resolve().parent / "generated" / "default"
    target_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else default_dir
    sys.exit(apply_all(target_dir))
