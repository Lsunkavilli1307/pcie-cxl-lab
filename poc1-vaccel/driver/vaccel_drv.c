// SPDX-License-Identifier: GPL-2.0
/*
 * vaccel_drv - Linux driver for the vaccel virtual PCIe accelerator.
 *
 * Structure (the same layers you find in GPU / NVMe / NIC drivers):
 *
 *   probe ............ enable device, map BARs, DMA mask, bus master,
 *                      MSI-X (INTx fallback), allocate command ring + fence,
 *                      program the device, save config state
 *   submission ....... validate user jobs, translate offsets to DMA
 *                      addresses, write descriptors, ONE doorbell per batch
 *   completion ....... device DMA-writes a fence counter, then raises MSI-X;
 *                      the IRQ handler wakes the waiter
 *   recovery (POC 3) . timeout/hang -> soft reset; AER error_detected /
 *                      slot_reset / resume; FLR reset_prepare / reset_done;
 *                      surprise removal (hot-unplug)
 *   user interface ... /dev/vaccelN: ioctls + mmap of a DMA host buffer and
 *                      of device memory (BAR2)
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/dma-mapping.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/kref.h>
#include <linux/idr.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/ktime.h>
#include <linux/aer.h>

#include "vaccel_hw.h"
#include "vaccel_uapi.h"

#define VACCEL_RING_SIZE        256
#define VACCEL_DEFAULT_TMO_MS   2000

static bool force_intx;
module_param(force_intx, bool, 0444);
MODULE_PARM_DESC(force_intx, "Use legacy INTx instead of MSI-X");

static DEFINE_IDA(vaccel_ida);

struct vaccel_dev {
	struct kref ref;
	struct pci_dev *pdev;
	void __iomem *regs;
	resource_size_t devmem_start, devmem_len;

	struct vaccel_desc *ring;       /* command ring, in host memory */
	dma_addr_t ring_dma;
	u32 tail;                       /* next free slot (driver producer index) */
	u32 *fence;                     /* device writes its COMPLETED count here */
	dma_addr_t fence_dma;
	u32 submitted;                  /* descriptors submitted since last reset */

	struct mutex lock;              /* serialises submission and recovery */
	wait_queue_head_t wq;
	bool dead;                      /* removed / permanently failed */
	bool frozen;                    /* AER: MMIO/DMA blocked until slot reset */
	bool halted;                    /* device reported HALTED via error IRQ */

	bool msix;
	int irq_intx;
	atomic_t irqs_done, irqs_error;
	u32 recoveries, aer_events;

	int id;
	char name[16];
	struct miscdevice misc;
};

struct vaccel_file {
	struct vaccel_dev *vd;
	void *hostbuf;
	dma_addr_t hostbuf_dma;
};

static void vaccel_release(struct kref *ref)
{
	struct vaccel_dev *vd = container_of(ref, struct vaccel_dev, ref);

	ida_free(&vaccel_ida, vd->id);
	pci_dev_put(vd->pdev);
	kfree(vd);
}

static inline u32 rd(struct vaccel_dev *vd, u32 reg)  { return readl(vd->regs + reg); }
static inline void wr(struct vaccel_dev *vd, u32 reg, u32 v) { writel(v, vd->regs + reg); }

/* ---------------------------------------------------------------- hw init */

/* Bring the device to a known state and point it at our ring and fence. */
static void vaccel_hw_init(struct vaccel_dev *vd)
{
	wr(vd, VACCEL_REG_CTRL, VACCEL_CTRL_RESET);
	vd->tail = 0;
	vd->submitted = 0;
	WRITE_ONCE(*vd->fence, 0);
	vd->halted = false;

	wr(vd, VACCEL_REG_RING_BASE_LO, lower_32_bits(vd->ring_dma));
	wr(vd, VACCEL_REG_RING_BASE_HI, upper_32_bits(vd->ring_dma));
	wr(vd, VACCEL_REG_RING_SIZE, VACCEL_RING_SIZE);
	wr(vd, VACCEL_REG_FENCE_LO, lower_32_bits(vd->fence_dma));
	wr(vd, VACCEL_REG_FENCE_HI, upper_32_bits(vd->fence_dma));
	wr(vd, VACCEL_REG_IRQ_STATUS, ~0u);
	wr(vd, VACCEL_REG_IRQ_MASK, VACCEL_IRQ_DONE | VACCEL_IRQ_ERROR);
	wr(vd, VACCEL_REG_CTRL, VACCEL_CTRL_ENABLE);
}

/* ---------------------------------------------------------------- interrupts */

static void vaccel_handle_error(struct vaccel_dev *vd)
{
	u32 st = rd(vd, VACCEL_REG_STATUS);

	atomic_inc(&vd->irqs_error);
	dev_warn_ratelimited(&vd->pdev->dev, "device error: code %u status 0x%x\n",
			     rd(vd, VACCEL_REG_ERR_CODE), st);
	if (st & VACCEL_STATUS_HALTED)
		vd->halted = true;
	wr(vd, VACCEL_REG_IRQ_STATUS, VACCEL_IRQ_ERROR);
	wake_up(&vd->wq);
}

static irqreturn_t vaccel_irq_done(int irq, void *data)
{
	struct vaccel_dev *vd = data;

	wr(vd, VACCEL_REG_IRQ_STATUS, VACCEL_IRQ_DONE);
	atomic_inc(&vd->irqs_done);
	wake_up(&vd->wq);
	return IRQ_HANDLED;
}

static irqreturn_t vaccel_irq_error(int irq, void *data)
{
	vaccel_handle_error(data);
	return IRQ_HANDLED;
}

/* INTx: one shared, level-triggered line; read the cause register */
static irqreturn_t vaccel_irq_intx(int irq, void *data)
{
	struct vaccel_dev *vd = data;
	u32 st = rd(vd, VACCEL_REG_IRQ_STATUS);

	if (!st || st == ~0u)          /* not ours, or device gone (all-ones read) */
		return IRQ_NONE;
	if (st & VACCEL_IRQ_ERROR)
		vaccel_handle_error(vd);
	if (st & VACCEL_IRQ_DONE)
		vaccel_irq_done(irq, vd);
	return IRQ_HANDLED;
}

static int vaccel_setup_irqs(struct vaccel_dev *vd)
{
	struct pci_dev *pdev = vd->pdev;
	int ret;

	if (!force_intx &&
	    pci_alloc_irq_vectors(pdev, VACCEL_MSIX_NVEC, VACCEL_MSIX_NVEC, PCI_IRQ_MSIX) == VACCEL_MSIX_NVEC) {
		vd->msix = true;
		ret = request_irq(pci_irq_vector(pdev, VACCEL_MSIX_VEC_DONE), vaccel_irq_done, 0,
				  "vaccel-done", vd);
		if (ret)
			goto err;
		ret = request_irq(pci_irq_vector(pdev, VACCEL_MSIX_VEC_ERROR), vaccel_irq_error, 0,
				  "vaccel-error", vd);
		if (ret) {
			free_irq(pci_irq_vector(pdev, VACCEL_MSIX_VEC_DONE), vd);
			goto err;
		}
		return 0;
	}
	ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_INTX);
	if (ret < 0)
		return ret;
	vd->irq_intx = pci_irq_vector(pdev, 0);
	ret = request_irq(vd->irq_intx, vaccel_irq_intx, IRQF_SHARED, "vaccel", vd);
	if (ret)
		goto err;
	return 0;
err:
	pci_free_irq_vectors(pdev);
	return ret;
}

static void vaccel_free_irqs(struct vaccel_dev *vd)
{
	if (vd->msix) {
		free_irq(pci_irq_vector(vd->pdev, VACCEL_MSIX_VEC_DONE), vd);
		free_irq(pci_irq_vector(vd->pdev, VACCEL_MSIX_VEC_ERROR), vd);
	} else {
		free_irq(vd->irq_intx, vd);
	}
	pci_free_irq_vectors(vd->pdev);
}

/* ---------------------------------------------------------------- submission */

static bool vaccel_reached(struct vaccel_dev *vd, u32 target)
{
	return (s32)(READ_ONCE(*vd->fence) - target) >= 0;
}

/* Translate a user offset into a device address and check it is in bounds. */
static int vaccel_xlate(struct vaccel_dev *vd, struct vaccel_file *vf, bool dev,
			u64 off, u32 len, u64 *out)
{
	u64 limit = dev ? vd->devmem_len : VACCEL_HOSTBUF_SIZE;

	if (off > limit || len > limit - off)
		return -EINVAL;
	*out = dev ? off : vf->hostbuf_dma + off;
	return 0;
}

static int vaccel_build_desc(struct vaccel_dev *vd, struct vaccel_file *vf,
			     const struct vaccel_job *j, struct vaccel_desc *d)
{
	bool use_src = j->opcode == VACCEL_OP_COPY || j->opcode == VACCEL_OP_CRC32 ||
		       j->opcode == VACCEL_OP_SCALE;
	bool use_dst = j->opcode == VACCEL_OP_COPY || j->opcode == VACCEL_OP_FILL ||
		       j->opcode == VACCEL_OP_SCALE;
	u64 src = 0, dst = 0;
	int ret;

	if (j->opcode > VACCEL_OP_SCALE || j->len > VACCEL_MAX_XFER ||
	    (j->flags & ~(VACCEL_JOB_SRC_DEV | VACCEL_JOB_DST_DEV)))
		return -EINVAL;
	if (use_src) {
		ret = vaccel_xlate(vd, vf, j->flags & VACCEL_JOB_SRC_DEV, j->src, j->len, &src);
		if (ret)
			return ret;
	}
	if (use_dst) {
		ret = vaccel_xlate(vd, vf, j->flags & VACCEL_JOB_DST_DEV, j->dst, j->len, &dst);
		if (ret)
			return ret;
	}
	memset(d, 0, sizeof(*d));
	d->opcode = cpu_to_le32(j->opcode);
	d->flags = cpu_to_le32(j->flags & (VACCEL_F_SRC_DEV | VACCEL_F_DST_DEV));
	d->src = cpu_to_le64(src);
	d->dst = cpu_to_le64(dst);
	d->len = cpu_to_le32(j->len);
	d->arg = cpu_to_le32(j->arg);
	d->status = cpu_to_le32(VACCEL_ST_PENDING);
	return 0;
}

/* Called with vd->lock held after a timeout or a HALTED report. */
static void vaccel_recover_locked(struct vaccel_dev *vd, const char *why)
{
	dev_err(&vd->pdev->dev, "%s (status 0x%x, head %u tail %u, fence %u/%u): resetting engine\n",
		why, rd(vd, VACCEL_REG_STATUS), rd(vd, VACCEL_REG_RING_HEAD), vd->tail,
		READ_ONCE(*vd->fence), vd->submitted);
	vaccel_hw_init(vd);
	vd->recoveries++;
}

static int vaccel_submit(struct vaccel_dev *vd, struct vaccel_file *vf,
			 struct vaccel_submit __user *usub)
{
	struct vaccel_submit sub;
	struct vaccel_job *jobs;
	u32 first, target, i;
	long left;
	u64 t0;
	int ret;

	if (copy_from_user(&sub, usub, sizeof(sub)))
		return -EFAULT;
	if (!sub.count || sub.count > VACCEL_MAX_BATCH)
		return -EINVAL;
	jobs = memdup_array_user(u64_to_user_ptr(sub.jobs), sub.count, sizeof(*jobs));
	if (IS_ERR(jobs))
		return PTR_ERR(jobs);

	mutex_lock(&vd->lock);
	if (vd->dead || vd->frozen) {
		ret = vd->dead ? -ENODEV : -EIO;
		goto out;
	}

	/* 1. write all descriptors; only the last one asks for an interrupt */
	first = vd->tail;
	for (i = 0; i < sub.count; i++) {
		struct vaccel_desc *d = &vd->ring[(first + i) & (VACCEL_RING_SIZE - 1)];

		ret = vaccel_build_desc(vd, vf, &jobs[i], d);
		if (ret)
			goto out;      /* nothing was published to the device yet */
	}
	vd->ring[(first + sub.count - 1) & (VACCEL_RING_SIZE - 1)].flags |= cpu_to_le32(VACCEL_F_IRQ);
	vd->tail = (first + sub.count) & (VACCEL_RING_SIZE - 1);
	target = vd->submitted + sub.count;

	/* 2. descriptors must be visible in memory before the device sees the doorbell */
	dma_wmb();
	t0 = ktime_get_ns();
	wr(vd, VACCEL_REG_RING_TAIL, vd->tail);         /* the doorbell: one MWr TLP */

	/* 3. sleep until the fence says our last descriptor is done */
	left = wait_event_timeout(vd->wq,
				  vaccel_reached(vd, target) || vd->halted || vd->frozen || vd->dead,
				  msecs_to_jiffies(sub.timeout_ms ?: VACCEL_DEFAULT_TMO_MS));
	sub.elapsed_ns = ktime_get_ns() - t0;

	if (!vaccel_reached(vd, target)) {
		if (vd->dead) {
			ret = -ENODEV;
		} else if (vd->frozen) {
			ret = -EIO;    /* AER recovery in progress; it re-inits the device */
		} else {
			vaccel_recover_locked(vd, left ? "device halted" : "job timeout");
			ret = left ? -EIO : -ETIMEDOUT;
		}
		goto out;
	}
	vd->submitted = target;

	/* 4. read per-descriptor completion status written back by the device */
	dma_rmb();
	for (i = 0; i < sub.count; i++) {
		struct vaccel_desc *d = &vd->ring[(first + i) & (VACCEL_RING_SIZE - 1)];

		jobs[i].status = le32_to_cpu(READ_ONCE(d->status));
		jobs[i].result = le32_to_cpu(READ_ONCE(d->result));
	}
	ret = 0;
	if (copy_to_user(u64_to_user_ptr(sub.jobs), jobs, sub.count * sizeof(*jobs)) ||
	    copy_to_user(usub, &sub, sizeof(sub)))
		ret = -EFAULT;
out:
	mutex_unlock(&vd->lock);
	kfree(jobs);
	return ret;
}

/* ---------------------------------------------------------------- file ops */

static int vaccel_open(struct inode *inode, struct file *f)
{
	struct vaccel_dev *vd = container_of(f->private_data, struct vaccel_dev, misc);
	struct vaccel_file *vf;

	vf = kzalloc(sizeof(*vf), GFP_KERNEL);
	if (!vf)
		return -ENOMEM;
	vf->hostbuf = dma_alloc_coherent(&vd->pdev->dev, VACCEL_HOSTBUF_SIZE,
					 &vf->hostbuf_dma, GFP_KERNEL);
	if (!vf->hostbuf) {
		kfree(vf);
		return -ENOMEM;
	}
	kref_get(&vd->ref);
	vf->vd = vd;
	f->private_data = vf;
	return 0;
}

static int vaccel_release_file(struct inode *inode, struct file *f)
{
	struct vaccel_file *vf = f->private_data;
	struct vaccel_dev *vd = vf->vd;

	/* make sure the device is not still working on this buffer */
	mutex_lock(&vd->lock);
	mutex_unlock(&vd->lock);
	dma_free_coherent(&vd->pdev->dev, VACCEL_HOSTBUF_SIZE, vf->hostbuf, vf->hostbuf_dma);
	kfree(vf);
	kref_put(&vd->ref, vaccel_release);
	return 0;
}

static int vaccel_mmap(struct file *f, struct vm_area_struct *vma)
{
	struct vaccel_file *vf = f->private_data;
	struct vaccel_dev *vd = vf->vd;
	u64 off = (u64)vma->vm_pgoff << PAGE_SHIFT;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (off == VACCEL_MMAP_HOSTBUF) {
		if (len > VACCEL_HOSTBUF_SIZE)
			return -EINVAL;
		vma->vm_pgoff = 0;
		return dma_mmap_coherent(&vd->pdev->dev, vma, vf->hostbuf, vf->hostbuf_dma, len);
	}
	if (off == VACCEL_MMAP_DEVMEM) {
		if (vd->dead)
			return -ENODEV;
		/* BAR2 is prefetchable memory: write-combining is allowed */
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
		vma->vm_pgoff = 0;
		return vm_iomap_memory(vma, vd->devmem_start, vd->devmem_len);
	}
	return -EINVAL;
}

static long vaccel_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct vaccel_file *vf = f->private_data;
	struct vaccel_dev *vd = vf->vd;
	int ret = 0;

	switch (cmd) {
	case VACCEL_IOC_SUBMIT:
		return vaccel_submit(vd, vf, (void __user *)arg);

	case VACCEL_IOC_INFO: {
		struct vaccel_info info = {};

		mutex_lock(&vd->lock);
		if (!vd->dead && !vd->frozen) {
			info.id = rd(vd, VACCEL_REG_ID);
			info.version = rd(vd, VACCEL_REG_VERSION);
			info.caps = rd(vd, VACCEL_REG_CAPS);
			info.devmem_mb = rd(vd, VACCEL_REG_DEVMEM_SIZE);
			info.completed = rd(vd, VACCEL_REG_COMPLETED);
			info.temp_mc = rd(vd, VACCEL_REG_TEMP_MC);
		}
		info.ring_size = VACCEL_RING_SIZE;
		info.irq_mode = vd->msix;
		info.irqs_done = atomic_read(&vd->irqs_done);
		info.irqs_error = atomic_read(&vd->irqs_error);
		info.recoveries = vd->recoveries;
		info.aer_events = vd->aer_events;
		mutex_unlock(&vd->lock);
		if (copy_to_user((void __user *)arg, &info, sizeof(info)))
			return -EFAULT;
		return 0;
	}
	case VACCEL_IOC_INJECT: {
		u32 what;

		if (get_user(what, (u32 __user *)arg))
			return -EFAULT;
		mutex_lock(&vd->lock);
		if (vd->dead || vd->frozen)
			ret = -EIO;
		else
			wr(vd, VACCEL_REG_ERR_INJECT, what);
		mutex_unlock(&vd->lock);
		return ret;
	}
	case VACCEL_IOC_RESET:
		mutex_lock(&vd->lock);
		if (vd->dead || vd->frozen) {
			ret = -EIO;
		} else {
			vaccel_hw_init(vd);
			vd->recoveries++;
		}
		mutex_unlock(&vd->lock);
		return ret;
	}
	return -ENOTTY;
}

static const struct file_operations vaccel_fops = {
	.owner = THIS_MODULE,
	.open = vaccel_open,
	.release = vaccel_release_file,
	.mmap = vaccel_mmap,
	.unlocked_ioctl = vaccel_ioctl,
};

/* ---------------------------------------------------------------- sysfs */

#define VACCEL_ATTR(_name, _expr)						\
static ssize_t _name##_show(struct device *dev, struct device_attribute *a, char *buf) \
{										\
	struct vaccel_dev *vd = pci_get_drvdata(to_pci_dev(dev));		\
	return sysfs_emit(buf, "%u\n", (u32)(_expr));				\
}										\
static DEVICE_ATTR_RO(_name)

VACCEL_ATTR(recoveries, vd->recoveries);
VACCEL_ATTR(aer_events, vd->aer_events);
VACCEL_ATTR(irqs_done, atomic_read(&vd->irqs_done));
VACCEL_ATTR(irqs_error, atomic_read(&vd->irqs_error));
VACCEL_ATTR(irq_mode_msix, vd->msix);

static struct attribute *vaccel_attrs[] = {
	&dev_attr_recoveries.attr,
	&dev_attr_aer_events.attr,
	&dev_attr_irqs_done.attr,
	&dev_attr_irqs_error.attr,
	&dev_attr_irq_mode_msix.attr,
	NULL
};
ATTRIBUTE_GROUPS(vaccel);

/* ---------------------------------------------------------------- probe/remove */

static int vaccel_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct vaccel_dev *vd;
	u32 devid;
	int ret;

	vd = kzalloc(sizeof(*vd), GFP_KERNEL);
	if (!vd)
		return -ENOMEM;
	kref_init(&vd->ref);
	mutex_init(&vd->lock);
	init_waitqueue_head(&vd->wq);
	vd->pdev = pci_dev_get(pdev);
	ret = ida_alloc(&vaccel_ida, GFP_KERNEL);
	if (ret < 0) {
		pci_dev_put(pdev);
		kfree(vd);
		return ret;
	}
	vd->id = ret;
	pci_set_drvdata(pdev, vd);

	ret = pcim_enable_device(pdev);
	if (ret)
		goto err_put;
	/* claim BAR0 (registers) and BAR2 (device memory) */
	ret = pcim_iomap_regions(pdev, BIT(VACCEL_BAR_REGS) | BIT(VACCEL_BAR_DEVMEM), "vaccel");
	if (ret)
		goto err_put;
	vd->regs = pcim_iomap_table(pdev)[VACCEL_BAR_REGS];

	devid = rd(vd, VACCEL_REG_ID);
	if (devid != VACCEL_ID_VALUE) {
		dev_err(&pdev->dev, "unexpected ID 0x%08x\n", devid);
		ret = -ENODEV;
		goto err_put;
	}
	vd->devmem_start = pci_resource_start(pdev, VACCEL_BAR_DEVMEM);
	vd->devmem_len = pci_resource_len(pdev, VACCEL_BAR_DEVMEM);

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		goto err_put;
	pci_set_master(pdev);

	vd->ring = dma_alloc_coherent(&pdev->dev, VACCEL_RING_SIZE * VACCEL_DESC_SIZE,
				      &vd->ring_dma, GFP_KERNEL);
	vd->fence = dma_alloc_coherent(&pdev->dev, PAGE_SIZE, &vd->fence_dma, GFP_KERNEL);
	if (!vd->ring || !vd->fence) {
		ret = -ENOMEM;
		goto err_dma;
	}

	ret = vaccel_setup_irqs(vd);
	if (ret)
		goto err_dma;

	vaccel_hw_init(vd);
	pci_save_state(pdev);      /* restored after AER slot reset */

	snprintf(vd->name, sizeof(vd->name), "vaccel%d", vd->id);
	vd->misc.minor = MISC_DYNAMIC_MINOR;
	vd->misc.name = vd->name;
	vd->misc.fops = &vaccel_fops;
	vd->misc.parent = &pdev->dev;
	ret = misc_register(&vd->misc);
	if (ret)
		goto err_irq;

	dev_info(&pdev->dev,
		 "%s: v%u.%u, regs %pR, devmem %pR (%llu MiB), %s, ring %u x %u B\n",
		 vd->name, rd(vd, VACCEL_REG_VERSION) >> 16, rd(vd, VACCEL_REG_VERSION) & 0xffff,
		 &pdev->resource[VACCEL_BAR_REGS], &pdev->resource[VACCEL_BAR_DEVMEM],
		 (unsigned long long)vd->devmem_len >> 20, vd->msix ? "MSI-X x2" : "INTx",
		 VACCEL_RING_SIZE, VACCEL_DESC_SIZE);
	return 0;

err_irq:
	vaccel_free_irqs(vd);
err_dma:
	if (vd->ring)
		dma_free_coherent(&pdev->dev, VACCEL_RING_SIZE * VACCEL_DESC_SIZE, vd->ring, vd->ring_dma);
	if (vd->fence)
		dma_free_coherent(&pdev->dev, PAGE_SIZE, vd->fence, vd->fence_dma);
err_put:
	kref_put(&vd->ref, vaccel_release);
	return ret;
}

static void vaccel_remove(struct pci_dev *pdev)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	/* 1. stop new users and wake anyone waiting for the hardware */
	vd->dead = true;
	wake_up_all(&vd->wq);
	misc_deregister(&vd->misc);

	/* 2. wait for an in-flight submission to leave, then quiesce the device */
	mutex_lock(&vd->lock);
	if (pci_device_is_present(pdev))
		wr(vd, VACCEL_REG_CTRL, VACCEL_CTRL_RESET);   /* stop DMA before freeing memory */
	else
		dev_warn(&pdev->dev, "surprise removal: device already gone\n");
	vaccel_free_irqs(vd);
	dma_free_coherent(&pdev->dev, VACCEL_RING_SIZE * VACCEL_DESC_SIZE, vd->ring, vd->ring_dma);
	dma_free_coherent(&pdev->dev, PAGE_SIZE, vd->fence, vd->fence_dma);
	mutex_unlock(&vd->lock);
	dev_info(&pdev->dev, "%s removed (recoveries %u, aer events %u)\n",
		 vd->name, vd->recoveries, vd->aer_events);

	/* open files keep vd alive until they are closed */
	kref_put(&vd->ref, vaccel_release);
}

/* ---------------------------------------------------------------- AER (POC 3) */

static pci_ers_result_t vaccel_error_detected(struct pci_dev *pdev, pci_channel_state_t state)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	vd->aer_events++;
	dev_warn(&pdev->dev, "AER error_detected, channel state %d\n", state);
	switch (state) {
	case pci_channel_io_normal:             /* non-fatal: link still works */
		return PCI_ERS_RESULT_CAN_RECOVER;
	case pci_channel_io_frozen:             /* fatal: stop touching the device */
		vd->frozen = true;
		wake_up_all(&vd->wq);
		return PCI_ERS_RESULT_NEED_RESET;
	case pci_channel_io_perm_failure:
	default:
		vd->dead = true;
		wake_up_all(&vd->wq);
		return PCI_ERS_RESULT_DISCONNECT;
	}
}

static pci_ers_result_t vaccel_mmio_enabled(struct pci_dev *pdev)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	/* non-fatal path: is the device still answering sensibly? */
	if (rd(vd, VACCEL_REG_ID) != VACCEL_ID_VALUE)
		return PCI_ERS_RESULT_NEED_RESET;
	return PCI_ERS_RESULT_RECOVERED;
}

static pci_ers_result_t vaccel_slot_reset(struct pci_dev *pdev)
{
	/* the link/device was reset: config space is back to defaults */
	pci_restore_state(pdev);
	pci_save_state(pdev);
	pci_set_master(pdev);
	dev_info(&pdev->dev, "AER slot reset done\n");
	return PCI_ERS_RESULT_RECOVERED;
}

static void vaccel_resume(struct pci_dev *pdev)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	mutex_lock(&vd->lock);
	if (vd->frozen || (rd(vd, VACCEL_REG_STATUS) & VACCEL_STATUS_HALTED)) {
		vaccel_hw_init(vd);
		vd->recoveries++;
	}
	vd->frozen = false;
	mutex_unlock(&vd->lock);
	dev_info(&pdev->dev, "AER recovery complete, device back in service\n");
}

/* Function Level Reset requested through sysfs ("echo 1 > reset") */
static void vaccel_reset_prepare(struct pci_dev *pdev)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	mutex_lock(&vd->lock);          /* released in reset_done */
	dev_info(&pdev->dev, "FLR: quiescing\n");
}

static void vaccel_reset_done(struct pci_dev *pdev)
{
	struct vaccel_dev *vd = pci_get_drvdata(pdev);

	vaccel_hw_init(vd);             /* registers were wiped by the FLR */
	vd->recoveries++;
	mutex_unlock(&vd->lock);
	dev_info(&pdev->dev, "FLR: re-initialised\n");
}

static const struct pci_error_handlers vaccel_err_handlers = {
	.error_detected = vaccel_error_detected,
	.mmio_enabled = vaccel_mmio_enabled,
	.slot_reset = vaccel_slot_reset,
	.resume = vaccel_resume,
	.reset_prepare = vaccel_reset_prepare,
	.reset_done = vaccel_reset_done,
};

static const struct pci_device_id vaccel_ids[] = {
	{ PCI_DEVICE(VACCEL_VENDOR_ID, VACCEL_DEVICE_ID) },
	{ }
};
MODULE_DEVICE_TABLE(pci, vaccel_ids);

static struct pci_driver vaccel_driver = {
	.name = "vaccel",
	.id_table = vaccel_ids,
	.probe = vaccel_probe,
	.remove = vaccel_remove,
	.err_handler = &vaccel_err_handlers,
	.dev_groups = vaccel_groups,      /* sysfs: recoveries, aer_events, ... */
};
module_pci_driver(vaccel_driver);

MODULE_DESCRIPTION("vaccel virtual PCIe accelerator driver");
MODULE_LICENSE("GPL");
