#pragma once

struct UWaveWorksComponent;
struct UWeaponAttackData;
struct UWidget;
struct UWorld;
struct UWorldPartition;
struct FOverlappedFoliageElement;

// Address helpers
ARK_API DWORD64 GetAddress(const void* base, const std::string& name);
ARK_API LPVOID GetAddress(const std::string& name);

ARK_API LPVOID GetDataAddress(const std::string& name);

#include "ClassResolver.h"

ARK_API BitField GetBitField(const void* base, const std::string& name);
ARK_API BitField GetBitField(LPVOID base, const std::string& name);

// True if the loaded offsets cache has this offset or bitfield. Never logs, never throws and never
// counts as a missing symbol, so a plugin can check an address before GetAddress, GetDataAddress,
// GetBitField, NativeCall or a field accessor would end the process (or, with EssentialPlugins,
// skip or quarantine the plugin).
ARK_API bool HasOffset(const std::string& name) noexcept;
ARK_API bool HasBitField(const std::string& name) noexcept;

#define DECLARE_HOOK(name, returnType, ...) typedef returnType(__fastcall * name ## _Func)(__VA_ARGS__); \
inline name ## _Func name ## _original; \
returnType __fastcall Hook_ ## name(__VA_ARGS__)
