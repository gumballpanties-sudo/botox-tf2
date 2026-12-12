#pragma once
// Write a ConVar's string the way the game may keep it. The game owns m_pszString: ~ConVar (quit)
// and ChangeStringValue (a longer value) delete[] it (tier1/convar.cpp). So the block must always
// come from the game's allocator. A botox static there = c0000374 on every quit with fog on.
#include <cstddef>
#include <cstring>

inline constexpr int k_cvarStrCap = 32;

// alloc = tier0 Plat_Alloc. Returns false (nothing written) when there is no room and no new block.
// The short old block leaks, once per ConVar: another thread may still be reading it.
inline bool CvarStr_Write(char** ppStr, int* pLen, const char* val, void* (*alloc)(size_t))
{
    if (!ppStr || !pLen || !val) return false;
    const bool fits = *ppStr && *pLen >= k_cvarStrCap;
    char* buf = fits ? *ppStr : (alloc ? static_cast<char*>(alloc(k_cvarStrCap)) : nullptr);
    if (!buf) return false;
    size_t n = strlen(val);
    if (n > k_cvarStrCap - 1) n = k_cvarStrCap - 1;
    memcpy(buf, val, n);
    memset(buf + n, 0, k_cvarStrCap - n);
    if (!fits) { *ppStr = buf; *pLen = k_cvarStrCap; }   // pointer first: the game copies *pLen bytes
    return true;
}
