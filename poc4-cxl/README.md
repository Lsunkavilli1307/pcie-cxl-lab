# POC 4: CXL 2.0 Type-3 memory: topology, interleaved region, mailbox, poison, tiering

**Lessons:** 7. **Time:** 1-2 weeks. Strong fit for memory-domain roles and for Kandou's CXL/memory-fabric work.

## Topology
```
host (q35, cxl=on)
 └── pxb-cxl host bridge "cxl.1"  (ACPI CEDT: CHBS + CFMWS 4 GiB @ 0x490000000)
      └── cxl-rp root port
           └── cxl-upstream switch port
                ├── cxl-downstream ── cxl-type3 mem0 (256 MiB volatile)
                └── cxl-downstream ── cxl-type3 mem1 (256 MiB volatile)
```

## What the test does
1. Loads the Linux CXL stack (`cxl_acpi`, `cxl_pci`, `cxl_port`, `cxl_mem`) and prints the
   object tree (`cxl_topo.sh`: ports, endpoints, memdevs, HDM decoders).
2. Talks to the **mailbox** from user space (`cxl_mbox`): supported commands, Identify,
   Partition Info, Supported Logs + **Command Effects Log**, Timestamp.
3. **Creates a 2-way interleaved 512 MiB RAM region by hand through sysfs**, then prints the
   committed decoders at host bridge, switch and both endpoints.
4. The region comes up as a **CPU-less NUMA node**; `numatest` binds 128 MiB to it with
   `mbind()` and proves with `move_pages()` that every page lives on CXL memory.
5. **Poison:** inject at mem1 DPA 0x1000, read the device's poison list, and see the
   kernel translate it to HPA 0x490003000 (check it with the interleave formula, lesson 7).
6. Takes the memory back from the OS (offline the memory blocks, unbind `kmem`, bind
   `device_dax`) and runs `daxtest` through `/dev/dax0.0`.

## Run
```sh
make test      # uses the lab QEMU; the stock Ubuntu QEMU 8.2 also has CXL but is older
make shell     # explore: /lab/cxl_topo.sh ; /lab/cxl_mbox /dev/cxl/mem0 all
```
Expected (abridged):
```
[PASS] Identify reports 256 MiB volatile
[PASS] region committed: HDM decoders programmed at every level
  decoder2.0   hpa 0x490000000+0x20000000 ways 2 gran 4096 targets [0,1] region region0
  node1: 524288 kB, cpus []
numatest: 128 MiB bound to node 1: ... 32768/32768 pages on node 1, 0 errors
[PASS] poison list: DPA 0x1000 of mem1, translated by the kernel to HPA 0x490003000 in region0
[PASS] 128 MiB load/store through /dev/dax0.0 (direct mapping of the region)
POC4 ALL TESTS PASSED
```

## Notes worth knowing (interview material)
- **`-cpu max,-hypervisor`:** Linux refuses to commit a CXL region inside a VM ("Failed to
  synchronize CPU cache state") because it cannot guarantee cache invalidation for the new
  HPA range there. The flag hides the hypervisor CPUID bit so the emulated platform behaves
  like bare metal. Explaining *why* is more valuable than the workaround.
- **Target order matters:** the interleave position of each endpoint must match the
  switch's downstream port order; the kernel validates it at attach time.
- **Get Health Info** is not implemented by QEMU 9.2's Type-3 model; `cxl_mbox` discovers
  that from the device's Command Effects Log instead of failing.
- Bandwidth numbers are emulation speed (TCG), not CXL performance.

## Extensions
1. **Dynamic Capacity Device:** QEMU `cxl-type3` with `num-dc-regions`, add extents with
   QMP `cxl-add-dynamic-capacity`, watch the kernel event log (needs a newer guest kernel).
2. **Events:** inject a General Media / DRAM event with QMP (`cxl-inject-general-media-event`)
   and trace `cxl_general_media` in tracefs.
3. **Persistent memory:** a `persistent-memdev` + LSA, create a pmem region, namespaces via the labels.
4. **4-way interleave across two host bridges** (two `pxb-cxl`, CFMWS with two targets).
5. **Write the device side:** a mailbox command handler in C (Identify, Get Health Info,
   poison list) as firmware for a microcontroller, tested against `cxl_mbox` through a
   QEMU device model; this is what CXL controller firmware teams build.
