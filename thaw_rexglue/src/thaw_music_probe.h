#pragma once

#include <cstdint>

struct PPCContext;

#ifdef __cplusplus
extern "C" {
#endif

// Hook declarations for THAW music instrumentation probe
void ThawProbe_sub_820C2F30(PPCContext& ctx, uint8_t* base);
void ThawProbe_sub_820C30C0(PPCContext& ctx, uint8_t* base);
void ThawProbe_sub_820C4D68(PPCContext& ctx, uint8_t* base);
void ThawProbe_sub_820C7590(PPCContext& ctx, uint8_t* base);
void ThawProbe_XMAInitializeContext(PPCContext& ctx, uint8_t* base);
void ThawProbe_OnFrame(PPCContext& ctx, uint8_t* base);

void ThawProbe_GetArraySize(PPCContext& ctx, uint8_t* base);
void ThawProbe_AddMusicTrackCFunc(PPCContext& ctx, uint8_t* base);
void ThawProbe_sub_820C83D0(PPCContext& ctx, uint8_t* base, uint32_t ctrl_ptr);
void ThawProbe_sub_820C6F68(PPCContext& ctx, uint8_t* base, uint32_t slot_ptr);
void ThawProbe_NotifySaveLoaded();

// Route B (§95): Separate track names and titles buffer queries
uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx);
uint32_t Thaw_GetTitlesGuestAddr();

#ifdef __cplusplus
}
#endif
