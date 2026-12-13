#pragma once

#include "cu/snapshot.h"
#include "types.hpp"

// Core snapshot-provider registry.  Modules may register before or after the
// cu.snapshot module starts; the service enumerates this same table.
namespace cu {
namespace snapshot {

constexpr u32 MAX_PROVIDERS = 16;
constexpr u32 NAME_BYTES = 48;

bool initialize();
u32 count();
const CuSnapshotProvider* at(u32 index);
i32 register_provider(const CuSnapshotProvider* provider);
i32 unregister_provider(const char* name);

} // namespace snapshot
} // namespace cu
