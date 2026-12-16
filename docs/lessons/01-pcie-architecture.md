# Lesson 1: What PCIe really is, layer by layer

**Read before:** nothing. **Hands-on:** `poc0-edu-driver`, then `poc1-vaccel`.

---

## 1. Why PCIe exists

Before PCIe there was **PCI**: a *parallel, shared* bus. It had 32 or 64 data wires
side by side, and every card in the machine sat on the same wires.

That design hit two walls:

- **Skew.** With 32 wires in parallel, every bit of a word must arrive at the same
  moment. At higher clock speeds, small differences in wire length make some bits
  late, so the clock cannot keep going up.
- **Sharing.** All devices take turns on one bus. Adding a card slows everyone, and
  one misbehaving card can hang the whole bus.

PCIe threw the hardware design away and kept the software view:

| | PCI | PCIe |
|---|---|---|
| Wires | parallel, shared | **serial, point-to-point** (one link per device) |
| Data | signals on wires per clock | **packets** |
| Scaling | wider bus / faster clock (hits a wall) | more **lanes** (x1..x16) and faster lanes |
| Software view | config space, BARs, memory/IO | **the same**: backward compatible |

That last row is the key to everything in this lab: **to software, PCIe still looks like
PCI.** The OS reads config space, assigns BARs and does loads/stores to addresses.
Underneath, those become packets on serial links.

> Mental model: PCIe is a small, very fast, very reliable packet network inside the
> computer that *pretends to be a memory bus*.

## 2. Topology

```
                    +------------------+
                    |       CPU        |
                    +--------+---------+
                             |
                    +--------+---------+       +--------+
                    |   ROOT COMPLEX   |-------|  DRAM  |
                    | (Root Port 0..n) |       +--------+
                    +---+----------+---+
            Root Port 0 |          | Root Port 1
                 x16    |          |   x4
              +---------+--+    +--+--------------+
              |  Endpoint  |    |     SWITCH      |   <- upstream port
              |   (GPU)    |    +--+-----------+--+
              +------------+       |           |      <- downstream ports
                             +-----+----+ +----+-----+
                             | Endpoint | | Endpoint |
                             |  (NVMe)  | |  (NIC)   |
                             +----------+ +----------+
```

- **Root Complex (RC):** the bridge between the CPU/memory world and the PCIe world.
  It turns CPU loads/stores into PCIe packets, and device packets (DMA) into memory
  accesses. In QEMU `q35` it is the emulated Intel Q35 chipset; in QEMU `virt` (Arm)
  it is the "generic PCIe host bridge" (`gpex`).
- **Root Port:** one PCIe "socket" out of the RC. Each one starts a link.
- **Link:** point-to-point connection between exactly two ports, made of **lanes**.
- **Lane:** one transmit pair + one receive pair (full duplex). x16 = 16 lanes; data is
  striped across lanes like RAID-0 across disks.
- **Switch:** a packet router: one **upstream** port, several **downstream** ports. To
  software, a switch is a set of PCI-to-PCI bridges (you will see exactly this in POC 2:
  `[104c:8232]` upstream, `[104c:8233]` downstream ports).
- **Endpoint:** the device: GPU, NVMe, NIC, our `vaccel`.

Every function has an address **BDF = Bus:Device.Function**, e.g. `01:00.0`. A card can
have several functions (a GPU often has `.0` graphics and `.1` HDMI audio). The OS
discovers the tree at boot: **enumeration** (lesson 3, POC 2 does it by hand).

**Where a retimer sits:** *inside a link*, for example between a root port and a GPU when
the copper is too long. Software does not see it as a device in the tree: it is
transparent at the packet level and works at the physical layer (lesson 8, POC 5).

## 3. The three layers

```
   Software (driver, OS)              Software
         |  load/store, DMA               ^
   +-----v--------------+          +------+-------------+
   | Transaction Layer  |  TLPs    | Transaction Layer  |
   +-----+--------------+          +------^-------------+
   | Data Link Layer    |  DLLPs   | Data Link Layer    |
   +-----+--------------+          +------^-------------+
   | Physical Layer     | ======== | Physical Layer     |
   +--------------------+   link   +--------------------+
```

Courier analogy: **transaction layer** = the parcel and its address label;
**data link layer** = the courier's tracking number, damage check and re-send;
**physical layer** = the truck and the road.

### 3.1 Transaction Layer: *what* is sent

It creates **TLPs (Transaction Layer Packets)**:

| TLP | Meaning | Example |
|---|---|---|
| **MRd** Memory Read | "give me N bytes at X" | CPU reads a GPU register |
| **MWr** Memory Write | "store these bytes at X" | doorbell write; device DMA into RAM |
| **CfgRd/CfgWr** | config space access | enumeration |
| **Cpl/CplD** | completion (without/with data) | the answer to a read |
| **Msg** | messages | legacy interrupts, errors (AER), power |

**Posted vs non-posted.** A memory **write is posted**: fire and forget, no reply, so it is
fast. **Reads and config accesses are non-posted**: a **completion** must come back. The
requester puts its **Requester ID** (its BDF) and a **Tag** into the request; the
completion carries the same values, like a ticket number at a bank counter.

That is why a register *read* is slow (round trip, CPU stalls) and a *write* is cheap.
Good drivers avoid reads on hot paths. In POC 1 the driver never reads a register to
learn that a job finished: the device *writes* a fence value into RAM instead.

**An interrupt is just a memory write.** With **MSI/MSI-X** the device sends an ordinary
MWr TLP to a special address; that write *is* the interrupt. POC 2 shows it bare-metal:
vaccel writes `0x50` to `0x08020040` (the Arm GICv2m doorbell) and the CPU gets INTID 80.

TLP sketch:
```
+------------+------------------------------------+-----------+------+
|  Header    | Fmt/Type, Length, Requester ID,    |  Payload  | ECRC |
|  3-4 DW    | Tag, Address                       |  0-4 KB   | opt. |
+------------+------------------------------------+-----------+------+
```

**Flow control.** The receiver advertises **credits** ("8 more headers, 512 bytes of data");
a sender may only transmit with credits. Packets are never dropped for lack of buffer
space; compare a restaurant that seats you only when a table is free.

### 3.2 Data Link Layer: reliability

The wire can flip bits. This layer makes each *link* reliable:

1. Each TLP gets a **sequence number** and an **LCRC** (32-bit checksum).
2. Receiver checks: good → **ACK**; bad → **NAK** and the sender **replays** it from its
   **replay buffer** (TLPs stay there until ACKed).
3. ACK/NAK and credit updates travel in small **DLLPs**, which never cross a switch.

Above this layer every TLP arrives exactly once, in order, intact. When it goes wrong
(bad LCRC, replay timeouts) you get **AER errors**: "Bad TLP" in POC 3 is exactly an
LCRC failure reported as a *correctable* error, because the replay fixed it.

### 3.3 Physical Layer (plain version)

- **Differential pairs:** each direction of a lane is two wires carrying opposite signals;
  the receiver looks at the *difference*, so noise that hits both wires cancels.
- **SerDes:** serializer/deserializer. Turns the chip's parallel data into one very fast
  bit stream and back. There is no clock wire: the receiver *recovers the clock from the data*.
- **Encoding:**

| Gen | Rate/lane | Encoding |
|---|---|---|
| 1 | 2.5 GT/s | 8b/10b (20 % overhead) |
| 2 | 5 GT/s | 8b/10b |
| 3 | 8 GT/s | 128b/130b (~1.5 %) |
| 4 | 16 GT/s | 128b/130b |
| 5 | 32 GT/s | 128b/130b |
| 6 | 64 GT/s | PAM4, fixed-size FLITs with FEC |

- **Link training (LTSSM):** at power-up the two ends know nothing about each other.
  Detect (is anyone there?) → Polling (lock onto each other's bits) → Configuration
  (agree width and lane numbers) → **L0** (normal). **Recovery** is used to change speed
  or fix problems. Links always start at Gen1 and climb through Recovery.
- **Equalization:** at 16-32 GT/s the signal at the end of a long trace is smeared, like
  shouting down a tunnel. The transmitter pre-shapes the signal (a **preset**, P0-P10),
  the receiver filters it, and the two sides negotiate the settings in phases 0-3. Quality
  is judged by the **eye** opening; **eye margin** is how far you are from errors.
  A **retimer** receives the signal fully, cleans it, and re-transmits it fresh: a relay
  runner halfway down the tunnel. POC 5 is the firmware that runs such a device.

## 4. One transaction end to end

Driver code: `u32 st = readl(bar0 + 0x14);` (vaccel STATUS register)

1. CPU executes a load to a physical address inside vaccel's **BAR0** window.
2. Root Complex sees the address belongs to PCIe, builds **MRd**: 1 DW, addr = BAR0+0x14,
   Requester ID = root port, Tag = 7.
3. Data link layer: seq #42 + LCRC, copy kept in the replay buffer.
4. Physical layer: encode, stripe across lanes, transmit.
5. A switch (if present) routes it by address to the right downstream port.
6. Device data link layer: LCRC OK → **ACK** #42.
7. Device transaction layer: "read offset 0x14" → STATUS value.
8. Device sends **CplD** with Tag 7 and 4 bytes.
9. RC matches Tag 7 to the waiting load; `readl` returns. The CPU was stalled throughout.

Reverse direction, **DMA** (POC 1, a COPY job finishing):
1. Device sends **MWr** TLPs to a host RAM buffer the driver gave it.
2. RC writes them into DRAM; no CPU involved.
3. Device writes the **fence** value (another MWr), then the **MSI-X** MWr → interrupt →
   the driver's handler wakes the waiting thread.

## 5. What QEMU emulates (be precise about this in interviews)

| Layer | QEMU | Where in this lab |
|---|---|---|
| Software view: config space, BARs, MMIO, DMA, MSI-X, AER registers | **yes, faithfully** | POC 0-4 |
| Transaction layer details (TLP bytes, credits) | abstracted: function calls, not packets | concept only |
| Data link layer (ACK/NAK, replay) | no | concept; AER injection in POC 3 |
| Physical layer (LTSSM, EQ, eyes) | no | modelled in firmware, POC 5 |

## 6. Check yourself

1. Two reasons PCIe moved from a parallel bus to serial links.
2. Why is `readl()` of a device register much slower than `writel()`?
3. What is an MSI-X interrupt, physically, on the link?
4. Which layer re-sends a corrupted packet, and how does it know?
5. What does a retimer do, and at which layer?
6. A link comes up at Gen1. How does it reach Gen4?
7. What does `03:00.1` mean?

## 7. Read next

- Eli Billauer, *Down to the TLP*: https://xillybus.com/tutorials/pci-express-tlp-pcie-primer-tutorial-guide-1
- MindShare, *PCI Express Technology 3.0* (Jackson, Budruk): chapters 1-3.
- Linux: https://docs.kernel.org/PCI/pci.html
