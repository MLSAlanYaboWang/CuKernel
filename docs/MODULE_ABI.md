# CuKernel Module ABI v1 (Beta v1)

## Scope

The kernel core loads every standard module as a CuKM from the embedded CuMB
bundle.  Modules run in ring 0 and share the kernel address space.  The ABI is
a C boundary; modules may use C++ internally but must export `cu_module_load`
with C linkage and must not rely on global constructors, exceptions, RTTI, or
a C++ runtime.

## Entry point

```c
const CuModuleDescriptor* cu_module_load(const CuKernelApi* api,
                                         CuModuleSelf* self);
```

The loader calls this after mapping the module's segments and before any
service is used.  The returned descriptor must have a compatible
`abi_major`, a name matching `module.tab`, a capability set contained in the
granted capability mask, resolved dependencies, and an `init` callback.
`init` runs in dependency order; `start` runs after all modules have
initialized; `stop`/`deinit` run in reverse order on unload.

## Services

A module publishes a named, versioned vtable:

```c
CuService service = {
    "cu.hello", 1, 0, sizeof(CuService), &vtable, instance, 0, 0
};
api->service_publish(&service);
```

`service_lookup` returns a copy with an incremented reference count.  The
kernel rejects duplicate service names, version-major mismatches, and
publications from a module that does not own the declared capability.  A
module cannot be unloaded while any service reference, thread, IRQ, mapping,
or allocation remains.

## Capabilities

Capabilities are a policy boundary, not a sandbox.  The Beta v1 mask includes
`log, console, memory, device, irq, mmio, dma, disk, fs, net, thread, process,
bridge, loader, snapshot, power, setting, drive, monitor, locker, test,
module, time, phys, vmm`.  Policy is generated from module manifests and
checked on API entry and service lookup.

## Fixed slots

- AMD64: base `0xFFFFFFFFD0000000`, 32 slots of 8 MiB.
- AArch64: a separate 48-bit window defined by `head/AArch64/module.hpp`
  (loader arrives in B1).
- CuKM v1 is non-PIE with no relocations.  Segments must fit in one slot;
  the loader rejects out-of-slot and W+X images.

## Integrity

CuMB entries carry SHA-256 of each CuKM.  The CuKM header carries a SHA-256
digest with the digest field zeroed.  The kernel validates both before mapping
code.  Signatures (Ed25519) are planned through CuLocker; Beta v1 treats the
hash as corruption detection, not as a defence against a malicious boot
loader.

## Snapshot providers

Modules register state with `snapshot_register`; the core keeps the registry
so modules loaded before CuSnapshot can participate.  Providers are versioned
and matched by module name, module build id, and ABI.  Beta v1 restores user
process active state (A), kernel threads at registered safe points (B), and
same-layout virtual memory/register state (C); arbitrary kernel stacks across
different layouts (D) are not a release guarantee.
