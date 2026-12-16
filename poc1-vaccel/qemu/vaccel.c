/*
 * vaccel - a small virtual PCIe accelerator for QEMU.
 *
 * Programming model: see poc1-vaccel/include/vaccel_hw.h and
 * poc1-vaccel/docs/vaccel-spec.md.
 *
 * What it models (the parts a GPU/accelerator driver engineer deals with):
 *   - PCIe endpoint with Express capability, AER, FLR
 *   - BAR0: control registers; BAR2: device memory ("VRAM"); BAR4: MSI-X
 *   - A command ring in host memory, consumed by the device via DMA after the
 *     driver writes the doorbell (RING_TAIL)
 *   - DMA engine: host<->device, device<->device, host<->host
 *   - Completion write-back into each descriptor + optional fence write-back
 *   - Interrupts: MSI-X (2 vectors) with INTx fallback
 *   - Fault injection (hang, AER correctable / non-fatal / fatal)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pcie.h"
#include "hw/pci/pcie_aer.h"
#include "hw/pci/msix.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "sysemu/dma.h"
#include "qom/object.h"
#include <zlib.h>

#include "vaccel_hw.h"

#define TYPE_VACCEL "vaccel"
OBJECT_DECLARE_SIMPLE_TYPE(VAccelState, VACCEL)

#define VACCEL_BATCH        64          /* descriptors per timer tick */
#define VACCEL_CHUNK        4096        /* bounce buffer size */

struct VAccelState {
    PCIDevice parent_obj;

    MemoryRegion regs;
    MemoryRegion devmem;
    uint8_t *devmem_ptr;

    QEMUTimer *timer;

    /* properties */
    uint32_t devmem_mb;
    uint32_t latency_ns;

    /* registers */
    uint32_t scratch;
    uint32_t ctrl;
    uint32_t status;
    uint32_t irq_status;
    uint32_t irq_mask;
    uint64_t ring_base;
    uint32_t ring_size;
    uint32_t ring_head;
    uint32_t ring_tail;
    uint64_t fence_addr;
    uint32_t completed;
    uint32_t err_code;
    uint32_t temp_mc;
};

/* ------------------------------------------------------------ interrupts */

static void vaccel_update_irq(VAccelState *s, uint32_t newly_set)
{
    PCIDevice *pdev = PCI_DEVICE(s);
    uint32_t pending = s->irq_status & s->irq_mask;

    if (msix_enabled(pdev)) {
        /* MSI-X is edge triggered: one message per newly raised cause */
        if (newly_set & s->irq_mask & VACCEL_IRQ_DONE) {
            msix_notify(pdev, VACCEL_MSIX_VEC_DONE);
        }
        if (newly_set & s->irq_mask & VACCEL_IRQ_ERROR) {
            msix_notify(pdev, VACCEL_MSIX_VEC_ERROR);
        }
        return;
    }
    /* INTx is level triggered: asserted while any enabled cause is pending */
    pci_set_irq(pdev, pending != 0);
}

static void vaccel_raise(VAccelState *s, uint32_t cause)
{
    uint32_t newly = cause & ~s->irq_status;

    s->irq_status |= cause;
    vaccel_update_irq(s, newly ? newly : cause);
}

/* ------------------------------------------------------------ data paths */

static bool devmem_range_ok(VAccelState *s, uint64_t off, uint32_t len)
{
    uint64_t size = (uint64_t)s->devmem_mb * MiB;
    return off <= size && len <= size - off;
}

/* read len bytes from "src" (host DMA address or devmem offset) */
static int vaccel_read(VAccelState *s, bool dev, uint64_t addr, void *buf,
                       uint32_t len)
{
    if (dev) {
        if (!devmem_range_ok(s, addr, len)) {
            return VACCEL_ST_BOUNDS;
        }
        memcpy(buf, s->devmem_ptr + addr, len);
        return VACCEL_ST_OK;
    }
    if (pci_dma_read(PCI_DEVICE(s), addr, buf, len) != MEMTX_OK) {
        return VACCEL_ST_DMA_ERR;
    }
    return VACCEL_ST_OK;
}

static int vaccel_write(VAccelState *s, bool dev, uint64_t addr,
                        const void *buf, uint32_t len)
{
    if (dev) {
        if (!devmem_range_ok(s, addr, len)) {
            return VACCEL_ST_BOUNDS;
        }
        memcpy(s->devmem_ptr + addr, buf, len);
        memory_region_set_dirty(&s->devmem, addr, len);
        return VACCEL_ST_OK;
    }
    if (pci_dma_write(PCI_DEVICE(s), addr, buf, len) != MEMTX_OK) {
        return VACCEL_ST_DMA_ERR;
    }
    return VACCEL_ST_OK;
}

/* Execute one descriptor. Returns a VACCEL_ST_* code; *result is optional output */
static int vaccel_execute(VAccelState *s, struct vaccel_desc *d, uint32_t *result)
{
    uint8_t buf[VACCEL_CHUNK];
    bool sdev = d->flags & VACCEL_F_SRC_DEV;
    bool ddev = d->flags & VACCEL_F_DST_DEV;
    uint32_t done = 0;
    uLong crc = crc32(0L, Z_NULL, 0);
    int st;

    *result = 0;
    if (d->len > VACCEL_MAX_XFER) {
        return VACCEL_ST_BAD_LEN;
    }

    switch (d->opcode) {
    case VACCEL_OP_NOP:
        return VACCEL_ST_OK;

    case VACCEL_OP_COPY:
    case VACCEL_OP_CRC32:
    case VACCEL_OP_SCALE:
        if (d->opcode == VACCEL_OP_SCALE && (d->len & 3)) {
            return VACCEL_ST_BAD_LEN;
        }
        while (done < d->len) {
            uint32_t n = MIN(VACCEL_CHUNK, d->len - done);
            st = vaccel_read(s, sdev, d->src + done, buf, n);
            if (st != VACCEL_ST_OK) {
                return st;
            }
            if (d->opcode == VACCEL_OP_CRC32) {
                crc = crc32(crc, buf, n);
            } else {
                if (d->opcode == VACCEL_OP_SCALE) {
                    for (uint32_t i = 0; i < n; i += 4) {
                        uint32_t v = ldl_le_p(buf + i);
                        stl_le_p(buf + i, v * d->arg);
                    }
                }
                st = vaccel_write(s, ddev, d->dst + done, buf, n);
                if (st != VACCEL_ST_OK) {
                    return st;
                }
            }
            done += n;
        }
        if (d->opcode == VACCEL_OP_CRC32) {
            *result = (uint32_t)crc;
        }
        return VACCEL_ST_OK;

    case VACCEL_OP_FILL:
        if (d->len & 3) {
            return VACCEL_ST_BAD_LEN;
        }
        for (uint32_t i = 0; i < VACCEL_CHUNK; i += 4) {
            stl_le_p(buf + i, d->arg);
        }
        while (done < d->len) {
            uint32_t n = MIN(VACCEL_CHUNK, d->len - done);
            st = vaccel_write(s, ddev, d->dst + done, buf, n);
            if (st != VACCEL_ST_OK) {
                return st;
            }
            done += n;
        }
        return VACCEL_ST_OK;

    default:
        return VACCEL_ST_BAD_OP;
    }
}

static bool vaccel_can_run(VAccelState *s)
{
    PCIDevice *pdev = PCI_DEVICE(s);

    return (s->ctrl & VACCEL_CTRL_ENABLE) &&
           !(s->status & VACCEL_STATUS_HALTED) &&
           (pdev->config[PCI_COMMAND] & PCI_COMMAND_MASTER) &&
           s->ring_size && s->ring_base;
}

static void vaccel_kick(VAccelState *s)
{
    if (vaccel_can_run(s) && s->ring_head != s->ring_tail) {
        s->status |= VACCEL_STATUS_BUSY;
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->latency_ns);
    }
}

/* The "engine": runs from a timer so completion is asynchronous, like hardware */
static void vaccel_process(void *opaque)
{
    VAccelState *s = opaque;
    uint32_t raise = 0;
    int budget = VACCEL_BATCH;

    while (vaccel_can_run(s) && s->ring_head != s->ring_tail && budget--) {
        uint64_t daddr = s->ring_base + (uint64_t)s->ring_head * VACCEL_DESC_SIZE;
        struct vaccel_desc d;
        uint32_t wb[2];
        uint32_t result;
        int st;

        if (pci_dma_read(PCI_DEVICE(s), daddr, &d, sizeof(d)) != MEMTX_OK) {
            /* cannot even fetch the descriptor: device halts */
            s->err_code = VACCEL_ST_DMA_ERR;
            s->status |= VACCEL_STATUS_HALTED;
            raise |= VACCEL_IRQ_ERROR;
            break;
        }
        d.opcode = le32_to_cpu(d.opcode);
        d.flags = le32_to_cpu(d.flags);
        d.src = le64_to_cpu(d.src);
        d.dst = le64_to_cpu(d.dst);
        d.len = le32_to_cpu(d.len);
        d.arg = le32_to_cpu(d.arg);

        st = vaccel_execute(s, &d, &result);

        /* completion write-back: status + result */
        wb[0] = cpu_to_le32(st);
        wb[1] = cpu_to_le32(result);
        pci_dma_write(PCI_DEVICE(s), daddr + VACCEL_DESC_STATUS_OFF, wb, sizeof(wb));

        s->ring_head = (s->ring_head + 1) & (s->ring_size - 1);
        s->completed++;
        s->temp_mc = MIN(s->temp_mc + 50, 95000);

        if (st != VACCEL_ST_OK) {
            s->err_code = st;
            raise |= VACCEL_IRQ_ERROR;
        }
        if (d.flags & VACCEL_F_IRQ) {
            raise |= VACCEL_IRQ_DONE;
        }
    }

    /* fence write-back after the batch: a 32-bit completed counter */
    if (s->fence_addr) {
        uint32_t f = cpu_to_le32(s->completed);
        pci_dma_write(PCI_DEVICE(s), s->fence_addr, &f, sizeof(f));
    }

    if (s->ring_head == s->ring_tail || !vaccel_can_run(s)) {
        s->status &= ~VACCEL_STATUS_BUSY;
    } else {
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->latency_ns);
    }
    if (raise) {
        vaccel_raise(s, raise);
    }
}

/* ------------------------------------------------------------ resets */

static void vaccel_soft_reset(VAccelState *s)
{
    timer_del(s->timer);
    s->ctrl = 0;
    s->status = VACCEL_STATUS_READY;
    s->irq_status = 0;
    s->irq_mask = 0;
    s->ring_base = 0;
    s->ring_size = 0;
    s->ring_head = 0;
    s->ring_tail = 0;
    s->fence_addr = 0;
    s->completed = 0;
    s->err_code = 0;
    s->temp_mc = 40000;
    pci_set_irq(PCI_DEVICE(s), 0);
}

/* full device reset: power-on, hot reset, or FLR */
static void vaccel_reset(DeviceState *dev)
{
    VAccelState *s = VACCEL(dev);

    vaccel_soft_reset(s);
    s->scratch = 0;
    msix_reset(PCI_DEVICE(s));
}

/* ------------------------------------------------------------ fault injection */

static void vaccel_inject(VAccelState *s, uint32_t what)
{
    PCIDevice *pdev = PCI_DEVICE(s);
    PCIEAERErr err = { .source_id = pci_requester_id(pdev) };

    switch (what) {
    case VACCEL_INJ_HANG:
        s->status |= VACCEL_STATUS_HALTED;
        s->status &= ~VACCEL_STATUS_BUSY;
        timer_del(s->timer);
        return;  /* a hung device does not tell anyone: the driver must notice */
    case VACCEL_INJ_AER_CORR:
        err.status = PCI_ERR_COR_BAD_TLP;
        err.flags = PCIE_AER_ERR_IS_CORRECTABLE;
        break;
    case VACCEL_INJ_AER_NONFATAL:
        err.status = PCI_ERR_UNC_COMP_ABORT;
        break;
    case VACCEL_INJ_AER_FATAL:
        err.status = PCI_ERR_UNC_MALF_TLP;
        s->status |= VACCEL_STATUS_HALTED;
        timer_del(s->timer);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "vaccel: unknown ERR_INJECT %u\n", what);
        return;
    }
    if (pcie_aer_inject_error(pdev, &err) < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "vaccel: AER injection failed\n");
    }
}

/* ------------------------------------------------------------ BAR0 */

static uint64_t vaccel_mmio_read(void *opaque, hwaddr addr, unsigned size)
{
    VAccelState *s = opaque;

    switch (addr) {
    case VACCEL_REG_ID:          return VACCEL_ID_VALUE;
    case VACCEL_REG_VERSION:     return VACCEL_VERSION_VALUE;
    case VACCEL_REG_CAPS:
        return VACCEL_CAPS_MSIX | VACCEL_CAPS_AER | VACCEL_CAPS_FLR | VACCEL_CAPS_DMA64;
    case VACCEL_REG_SCRATCH:     return ~s->scratch;
    case VACCEL_REG_CTRL:        return s->ctrl;
    case VACCEL_REG_STATUS:      return s->status;
    case VACCEL_REG_IRQ_STATUS:  return s->irq_status;
    case VACCEL_REG_IRQ_MASK:    return s->irq_mask;
    case VACCEL_REG_RING_BASE_LO: return (uint32_t)s->ring_base;
    case VACCEL_REG_RING_BASE_HI: return s->ring_base >> 32;
    case VACCEL_REG_RING_SIZE:   return s->ring_size;
    case VACCEL_REG_RING_HEAD:   return s->ring_head;
    case VACCEL_REG_RING_TAIL:   return s->ring_tail;
    case VACCEL_REG_FENCE_LO:    return (uint32_t)s->fence_addr;
    case VACCEL_REG_FENCE_HI:    return s->fence_addr >> 32;
    case VACCEL_REG_COMPLETED:   return s->completed;
    case VACCEL_REG_ERR_CODE:    return s->err_code;
    case VACCEL_REG_DEVMEM_SIZE: return s->devmem_mb;
    case VACCEL_REG_TEMP_MC:
        /* cool down a little every time someone looks */
        if (s->temp_mc > 40000) {
            s->temp_mc -= 10;
        }
        return s->temp_mc;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "vaccel: read of unknown reg 0x%"
                      HWADDR_PRIx "\n", addr);
        return 0;
    }
}

static void vaccel_mmio_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    VAccelState *s = opaque;
    uint32_t v = val;

    switch (addr) {
    case VACCEL_REG_SCRATCH:
        s->scratch = v;
        break;
    case VACCEL_REG_CTRL:
        if (v & VACCEL_CTRL_RESET) {
            vaccel_soft_reset(s);
            break;          /* RESET self-clears and ignores other bits */
        }
        s->ctrl = v & VACCEL_CTRL_ENABLE;
        vaccel_kick(s);
        break;
    case VACCEL_REG_IRQ_STATUS:     /* write-1-to-clear */
        s->irq_status &= ~v;
        vaccel_update_irq(s, 0);
        break;
    case VACCEL_REG_IRQ_MASK:
        s->irq_mask = v & (VACCEL_IRQ_DONE | VACCEL_IRQ_ERROR);
        vaccel_update_irq(s, 0);
        break;
    case VACCEL_REG_RING_BASE_LO:
        s->ring_base = deposit64(s->ring_base, 0, 32, v & ~(uint32_t)(VACCEL_DESC_SIZE - 1));
        break;
    case VACCEL_REG_RING_BASE_HI:
        s->ring_base = deposit64(s->ring_base, 32, 32, v);
        break;
    case VACCEL_REG_RING_SIZE:
        if (v < 2 || v > 4096 || !is_power_of_2(v)) {
            qemu_log_mask(LOG_GUEST_ERROR, "vaccel: bad RING_SIZE %u\n", v);
            break;
        }
        s->ring_size = v;
        s->ring_head = s->ring_tail = 0;
        break;
    case VACCEL_REG_RING_TAIL:      /* the doorbell */
        if (!s->ring_size) {
            break;
        }
        s->ring_tail = v & (s->ring_size - 1);
        vaccel_kick(s);
        break;
    case VACCEL_REG_FENCE_LO:
        s->fence_addr = deposit64(s->fence_addr, 0, 32, v & ~3u);
        break;
    case VACCEL_REG_FENCE_HI:
        s->fence_addr = deposit64(s->fence_addr, 32, 32, v);
        break;
    case VACCEL_REG_ERR_INJECT:
        vaccel_inject(s, v);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "vaccel: write to RO/unknown reg 0x%"
                      HWADDR_PRIx "\n", addr);
        break;
    }
}

static const MemoryRegionOps vaccel_mmio_ops = {
    .read = vaccel_mmio_read,
    .write = vaccel_mmio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/* ------------------------------------------------------------ config space */

static void vaccel_write_config(PCIDevice *pdev, uint32_t addr, uint32_t val, int len)
{
    VAccelState *s = VACCEL(pdev);

    pci_default_write_config(pdev, addr, val, len);
    pcie_cap_flr_write_config(pdev, addr, val, len);
    /* bus mastering might just have been enabled: resume work */
    if (range_covers_byte(addr, len, PCI_COMMAND)) {
        vaccel_kick(s);
    }
}

/* ------------------------------------------------------------ realize */

static void vaccel_realize(PCIDevice *pdev, Error **errp)
{
    VAccelState *s = VACCEL(pdev);
    uint64_t devmem_size;

    if (!s->devmem_mb || !is_power_of_2(s->devmem_mb) || s->devmem_mb > 1024) {
        error_setg(errp, "vaccel: devmem_mb must be a power of 2 in 1..1024");
        return;
    }
    devmem_size = (uint64_t)s->devmem_mb * MiB;

    pdev->config_write = vaccel_write_config;
    pci_config_set_interrupt_pin(pdev->config, 1);      /* INTA# */

    /* BAR0: registers */
    memory_region_init_io(&s->regs, OBJECT(s), &vaccel_mmio_ops, s,
                          "vaccel-regs", VACCEL_REGS_SIZE);
    pci_register_bar(pdev, VACCEL_BAR_REGS, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->regs);

    /* BAR2: device memory, directly mappable by the host (like GPU VRAM) */
    if (!memory_region_init_ram(&s->devmem, OBJECT(s), "vaccel-devmem",
                                devmem_size, errp)) {
        return;
    }
    s->devmem_ptr = memory_region_get_ram_ptr(&s->devmem);
    pci_register_bar(pdev, VACCEL_BAR_DEVMEM,
                     PCI_BASE_ADDRESS_SPACE_MEMORY |
                     PCI_BASE_ADDRESS_MEM_TYPE_64 |
                     PCI_BASE_ADDRESS_MEM_PREFETCH, &s->devmem);

    /* BAR4: MSI-X table and PBA */
    if (msix_init_exclusive_bar(pdev, VACCEL_MSIX_NVEC, VACCEL_BAR_MSIX, errp)) {
        return;
    }
    for (int i = 0; i < VACCEL_MSIX_NVEC; i++) {
        msix_vector_use(pdev, i);
    }

    /* PCI Express endpoint capability (standard config space, 0x40..0xFF) */
    if (pcie_endpoint_cap_init(pdev, 0x80) < 0) {
        error_setg(errp, "vaccel: failed to init PCIe capability");
        return;
    }
    pcie_cap_deverr_init(pdev);
    pcie_cap_flr_init(pdev);

    /* Extended capability: Advanced Error Reporting at 0x100 */
    if (pcie_aer_init(pdev, PCI_ERR_VER, 0x100, PCI_ERR_SIZEOF, errp) < 0) {
        return;
    }

    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, vaccel_process, s);
    vaccel_soft_reset(s);
}

static void vaccel_exit(PCIDevice *pdev)
{
    VAccelState *s = VACCEL(pdev);

    timer_free(s->timer);
    pcie_aer_exit(pdev);
    pcie_cap_exit(pdev);
    msix_uninit_exclusive_bar(pdev);
}

static Property vaccel_props[] = {
    DEFINE_PROP_UINT32("devmem_mb", VAccelState, devmem_mb, 16),
    DEFINE_PROP_UINT32("latency_ns", VAccelState, latency_ns, 20000),
    DEFINE_PROP_END_OF_LIST(),
};

static void vaccel_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    k->realize = vaccel_realize;
    k->exit = vaccel_exit;
    k->vendor_id = VACCEL_VENDOR_ID;
    k->device_id = VACCEL_DEVICE_ID;
    k->revision = VACCEL_REVISION;
    k->class_id = VACCEL_CLASS_CODE;
    dc->desc = "Virtual PCIe accelerator (learning device)";
    device_class_set_legacy_reset(dc, vaccel_reset);
    device_class_set_props(dc, vaccel_props);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
    dc->hotpluggable = true;
}

static const TypeInfo vaccel_info = {
    .name          = TYPE_VACCEL,
    .parent        = TYPE_PCI_DEVICE,
    .instance_size = sizeof(VAccelState),
    .class_init    = vaccel_class_init,
    .interfaces    = (InterfaceInfo[]) {
        { INTERFACE_PCIE_DEVICE },
        { }
    },
};

static void vaccel_register_types(void)
{
    type_register_static(&vaccel_info);
}

type_init(vaccel_register_types)
