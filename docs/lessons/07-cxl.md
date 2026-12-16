# Lesson 7: CXL (Compute Express Link) and memory devices

**Read before:** lessons 1-6. **Hands-on:** POC 4 (`guest-test.sh`, `cxl_topo.sh`,
`user/cxl_mbox.c`, `user/numatest.c`).

---

## 1. Why CXL exists

Two problems in data centers:
1. **Memory does not scale with cores.** DDR channels per CPU are limited by pins, so
   memory capacity and bandwidth per core are falling. AI and in-memory databases want more.
2. **Stranded memory.** Server A has spare DRAM while server B runs out; you cannot lend it.

CXL reuses the PCIe physical layer (same slots, same SerDes, same retimers) but adds
protocols that let the CPU **load/store to device memory with cache coherence**, instead of
DMA-copying it. It is an *interconnect for memory*, not only for I/O.

## 2. Three protocols on one link

| Protocol | What | PCIe analogue |
|---|---|---|
| **CXL.io** | discovery, config space, MMIO, DMA, interrupts | it *is* PCIe |
| **CXL.cache** | a device caches host memory coherently | none |
| **CXL.mem** | the host reads/writes device memory with plain loads/stores | none |

During link training the two sides negotiate "alternate protocol" mode (Flex Bus); after
that, CXL traffic is multiplexed in flits on the same lanes. A PCIe/CXL retimer must
understand this negotiation, which is why Kandou-style retimers say "CXL 2.0 compatible".

## 3. Device types

| Type | Protocols | Example |
|---|---|---|
| Type 1 | io + cache | SmartNIC/accelerator that caches host memory, no own memory |
| Type 2 | io + cache + mem | accelerator/GPU with its own memory, shared coherently |
| **Type 3** | io + mem | **memory expander** (DRAM on a card or module): what POC 4 uses |

Memory companies build Type-3 expanders (DDR4/DDR5 behind a CXL controller in an E3.S
module or add-in card). Their firmware (controller bring-up, RAS, mailbox, telemetry,
firmware update) is exactly the kind of work memory-domain firmware teams do.

## 4. Versions in one table

| Version | Key additions |
|---|---|
| 1.1 | direct attach, one host |
| 2.0 | **switching** (one level), **memory pooling**, hot-plug, persistent memory, link encryption (IDE) |
| 3.x | 64 GT/s (PCIe 6 PHY), multi-level switching, fabrics, memory **sharing**, **Dynamic Capacity Devices** |

QEMU's emulation focuses on 2.0+ Type 3 (plus switches and DCD), which is what POC 4 uses.
QEMU does not model coherency itself (no CXL.cache behaviour), so this lab covers
CXL.io + CXL.mem software flows.

## 5. How memory gets mapped: HPA → DPA through HDM decoders

Words:
- **HPA**: host physical address (what the CPU uses).
- **DPA**: device physical address (offset inside one memory device).
- **HDM decoder**: Host-managed Device Memory decoder: a hardware window that says
  "HPA range X..Y is interleaved across these N targets with granularity G".

Decoders exist at **every level**: host bridge, switch upstream port, endpoint. A CPU load
to a CXL HPA walks down:
```
CPU load HPA 0x490003000
 -> platform window (ACPI CEDT CFMWS: 4 GiB at 0x490000000, routed to host bridge cxl.1)
 -> host bridge decoder  (decoder1.0: 1 way -> root port 0)
 -> switch decoder       (decoder2.0: 2 ways, 4 KiB granularity -> downstream port 0 or 1)
 -> endpoint decoder     (decoder3.0 on mem1: HPA range -> DPA 0..256 MiB)
 -> DRAM on the device at DPA 0x1000
```
POC 4 prints these decoders after committing the region:
```
decoder0.0   hpa 0x490000000+0x100000000 ways 1 gran 256 targets [12]        <- CFMWS (root)
decoder1.0   hpa 0x490000000+0x20000000 ways 1 gran 4096 targets [0]         <- host bridge
decoder2.0   hpa 0x490000000+0x20000000 ways 2 gran 4096 targets [0,1]       <- switch
decoder3.0   hpa 0x490000000+0x20000000 ways 2 gran 4096 mode ram dpa 0x0+0x10000000   <- mem1
decoder4.0   hpa 0x490000000+0x20000000 ways 2 gran 4096 mode ram dpa 0x0+0x10000000   <- mem0
```

### Interleave math (worth knowing cold)
With **W** ways and granularity **G**, for an offset `o` into the region:
```
position (which device) = (o / G) mod W
DPA on that device      = (o / (G*W)) * G + (o mod G)
```
Reverse (DPA → HPA) for the device at position `p`:
```
o = (DPA / G) * G * W + p * G + (DPA mod G)
```
Check with POC 4: poison injected at **DPA 0x1000 on mem1**, mem1 is position 1, G = 0x1000, W = 2:
`o = 1 * 0x1000 * 2 + 1 * 0x1000 + 0 = 0x3000` → HPA `0x490000000 + 0x3000 = 0x490003000`.
The kernel printed exactly `hpa=0x490003000`. Interleaving spreads consecutive 4 KiB chunks
across devices so a streaming access uses the bandwidth of all of them, the same idea as
DDR channel interleaving.

## 6. Discovery: who tells the OS what

- **ACPI CEDT** (CXL Early Discovery Table): CHBS (where each host bridge's CXL registers
  are) and **CFMWS** (fixed memory windows the platform reserved for CXL, with their
  interleave rules). QEMU's `-M cxl-fmw.0.targets.0=cxl.1,cxl-fmw.0.size=4G` creates one.
- **DVSECs** in PCIe config space (vendor ID 0x1E98, the CXL consortium) mark a function as
  CXL and locate its register blocks (component registers with HDM decoders; device
  registers with the **mailbox**). `pcicfg` in POC 1 can show DVSEC entries if you point it
  at a CXL device.
- Linux turns this into objects under `/sys/bus/cxl/devices`: `root0`, `port*`,
  `endpoint*`, `mem*`, `decoder*`, `region*`. `cxl_topo.sh` prints them.

## 7. Regions: assembling decoders into usable memory

A **region** is "this HPA range, made of these DPA ranges, with this interleave". POC 4
builds one by hand through sysfs (what `cxl create-region` from the ndctl project does):
```sh
R=$(cat decoder0.0/create_ram_region); echo $R > decoder0.0/create_ram_region
echo 4096 > $R/interleave_granularity; echo 2 > $R/interleave_ways
echo $((512<<20)) > $R/size
echo ram > decoder3.0/mode; echo $((256<<20)) > decoder3.0/dpa_size     # each endpoint
echo decoder4.0 > $R/target0; echo decoder3.0 > $R/target1               # position order matters
echo 1 > $R/commit                                                       # programs every HDM decoder
```
Then the region becomes memory, one of two ways:
- **System RAM** (dax `kmem`): a **CPU-less NUMA node**. Applications get it through NUMA
  policy (`mbind`, `numactl --membind`), or the kernel's memory tiering moves cold pages
  there. POC 4's `numatest` binds 128 MiB to that node and proves every page landed there
  with `move_pages()`.
- **device-DAX** (`/dev/daxX.Y`): an application maps the region directly (databases,
  custom allocators). POC 4 offlines the memory, rebinds it to `device_dax`, and runs
  `daxtest` through `/dev/dax0.0`.

**VM gotcha you hit in POC 4:** Linux refuses `commit` when it sees it runs under a
hypervisor ("Failed to synchronize CPU cache state"), because before new memory appears at
an HPA the CPU caches must be invalidated for that range, and that cannot be guaranteed
inside a VM. The lab hides the hypervisor CPUID bit (`-cpu max,-hypervisor`) so the
emulated platform behaves like bare metal. Being able to explain this kind of issue is
worth more in an interview than the happy path.

## 8. The mailbox: managing a memory device

Every CXL memory device has a **mailbox** in its device registers: write opcode + payload,
ring a doorbell, poll/IRQ, read return code + output. It is the management plane, the
same pattern as the vaccel doorbell but for control commands. `cxl_mbox.c` uses the
kernel's safe pass-through (`CXL_MEM_SEND_COMMAND`):

| Opcode | Command | Used for |
|---|---|---|
| 0x4000 | Identify Memory Device | capacities, LSA size, poison limits |
| 0x4100 | Get Partition Info | volatile/persistent split |
| 0x4200 | Get Health Info | temperature, life used, error counts (not implemented by QEMU 9.2; the tool detects that from the CEL) |
| 0x0400/0x0401 | Get Supported Logs / Get Log | the **Command Effects Log** lists every opcode the device implements |
| 0x0100.. | Event records | media errors, DRAM ECC events |
| 0x02xx | Firmware info / transfer / activate | firmware update |
| 0x43xx | Poison list / inject / clear | RAS |
| 0x48xx | Dynamic capacity | add/release memory at runtime (CXL 3.x) |

Writing the *device side* of these commands (the firmware that answers them) is a typical
job at a memory/CXL controller company.

## 9. Poison and RAS

A DRAM error that ECC cannot correct produces **poisoned** data: the device marks the
location, returns poison on reads, and the host must not consume it silently (it triggers
machine-check handling / memory-failure in Linux, which kills or isolates the user). The
device keeps a **poison list** (DPAs). POC 4 injects poison through the kernel's debugfs
(which sends Inject Poison 0x4301), reads the list back (Get Poison List 0x4300 via
`trigger_poison_list`), and shows the kernel translating DPA → HPA within the region.

## 10. Check yourself
1. Which CXL protocol lets the CPU read device memory with a load instruction?
2. What is the difference between a Type 2 and a Type 3 device?
3. Compute the HPA of DPA 0x5000 on the position-0 device in POC 4's region.
4. Who programs the root (CFMWS) decoder, and who programs the switch decoder?
5. Why does Linux online CXL memory as a node without CPUs?
6. Why refuse region commit inside a VM?

(3: o = (0x5000/0x1000)*0x2000 + 0 = 0xA000 → 0x49000A000.)

## 11. Read next
- https://docs.kernel.org/driver-api/cxl/index.html (Linux CXL driver docs, theory of operation)
- QEMU `docs/system/devices/cxl.rst`
- CXL Consortium white papers (computeexpresslink.org): "Introduction to CXL", "CXL 2.0/3.0 overview"
