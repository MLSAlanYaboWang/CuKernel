#ifndef CU_SNAPSHOT_H
#define CU_SNAPSHOT_H

#include "abi.h"

typedef struct CuSnapshotWriter CuSnapshotWriter;
typedef struct CuSnapshotReader CuSnapshotReader;

/*
 * A module registers one provider per independent state domain.  The core
 * keeps the registry so modules loaded before CuSnapshot can still publish
 * state.  Beta v1 uses the provider to serialize logical state; the A/B/C
 * active-state levels are implemented by CuSnapshot on top of it.
 */
typedef struct CuSnapshotProvider {
    CuU32 struct_size;
    const char* name;
    CuU32 version;
    CuU32 flags;
    CuI32 (*save)(void* instance, CuSnapshotWriter* writer);
    CuI32 (*restore)(void* instance, CuSnapshotReader* reader);
    void* instance;
} CuSnapshotProvider;

#endif /* CU_SNAPSHOT_H */
