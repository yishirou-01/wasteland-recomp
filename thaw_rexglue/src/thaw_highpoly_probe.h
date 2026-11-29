#pragma once
#include <rex/ppc.h>
#include <cstdint>

extern thread_local bool g_in_character_mesh;

void HighpolyProbe_OnFrame(PPCContext& ctx, uint8_t* base);
void HighpolyProbe_OnDIP(PPCContext& ctx, uint8_t* base);
void HighpolyProbe_GetSkinStats(uint64_t* total_skin_ns, uint64_t* total_calls);


