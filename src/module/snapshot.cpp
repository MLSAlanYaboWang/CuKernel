#include "snapshot.hpp"

#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace snapshot {

namespace {

struct Slot {
    bool used;
    CuSnapshotProvider provider;
    char name[NAME_BYTES];
};

Slot g_slots[MAX_PROVIDERS];
u32 g_count = 0;

Slot* find(const char* name)
{
    if (name == nullptr) {
        return nullptr;
    }
    for (u32 index = 0; index < MAX_PROVIDERS; ++index) {
        if (g_slots[index].used &&
            strcmp(g_slots[index].name, name) == 0) {
            return &g_slots[index];
        }
    }
    return nullptr;
}

} // namespace

bool initialize()
{
    for (u32 index = 0; index < MAX_PROVIDERS; ++index) {
        g_slots[index] = Slot{};
    }
    g_count = 0;
    return true;
}

u32 count()
{
    return g_count;
}

const CuSnapshotProvider* at(u32 index)
{
    u32 seen = 0;
    for (u32 slot = 0; slot < MAX_PROVIDERS; ++slot) {
        if (!g_slots[slot].used) {
            continue;
        }
        if (seen == index) {
            return &g_slots[slot].provider;
        }
        ++seen;
    }
    return nullptr;
}

i32 register_provider(const CuSnapshotProvider* provider)
{
    if (provider == nullptr || provider->name == nullptr ||
        provider->name[0] == '\0' ||
        provider->struct_size < sizeof(CuSnapshotProvider)) {
        return CU_ERR_INVALID;
    }
    if (find(provider->name) != nullptr) {
        return CU_ERR_BUSY;
    }
    for (u32 index = 0; index < MAX_PROVIDERS; ++index) {
        if (g_slots[index].used) {
            continue;
        }
        g_slots[index].used = true;
        g_slots[index].provider = *provider;
        usize length = strlen(provider->name);
        if (length >= NAME_BYTES) {
            length = NAME_BYTES - 1;
        }
        memcpy(g_slots[index].name, provider->name, length);
        g_slots[index].name[length] = '\0';
        g_slots[index].provider.name = g_slots[index].name;
        ++g_count;
        return CU_OK;
    }
    return CU_ERR_NOMEM;
}

i32 unregister_provider(const char* name)
{
    Slot* slot = find(name);
    if (slot == nullptr) {
        return CU_ERR_INVALID;
    }
    *slot = Slot{};
    if (g_count != 0) {
        --g_count;
    }
    return CU_OK;
}

} // namespace snapshot
} // namespace cu
