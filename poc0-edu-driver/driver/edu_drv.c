// SPDX-License-Identifier: GPL-2.0
/*
 * edu_drv - Phase 0 warm-up: a complete PCI driver for QEMU's "edu" device.
 *
 * What this driver exercises (each one is a PCIe concept from the lessons):
 *   probe/remove ........ how the PCI core matches vendor:device IDs to a driver
 *   pci_enable_device ... turning on memory decoding in the COMMAND register
 *   BAR0 mapping ........ MMIO: CPU loads/stores become PCIe MRd/MWr TLPs
 *   MSI (or INTx) ....... an interrupt that is really a memory write
 *   bus mastering + DMA . the device reading/writing host RAM by itself
 *   DMA mask ............ edu only drives 28 address bits
 *
 * User space talks to it through /dev/edu (ioctls in edu_uapi.h).
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/dma-mapping.h>
#include <linux/completion.h>
#include <linux/uaccess.h>
#include <linux/io-64-nonatomic-lo-hi.h>
#include "edu_uapi.h"

#define EDU_VENDOR          0x1234
#define EDU_DEVICE          0x11e8

/* BAR0 registers (docs/specs/edu.rst in QEMU) */
#define EDU_REG_ID          0x00
#define EDU_REG_LIVE        0x04
#define EDU_REG_FACT        0x08
#define EDU_REG_STATUS      0x20
#define   EDU_STATUS_BUSY       0x01
#define   EDU_STATUS_IRQFACT    0x80
#define EDU_REG_IRQ_STATUS  0x24
#define EDU_REG_IRQ_RAISE   0x60
#define EDU_REG_IRQ_ACK     0x64
#define EDU_REG_DMA_SRC     0x80
#define EDU_REG_DMA_DST     0x88
#define EDU_REG_DMA_CNT     0x90
#define EDU_REG_DMA_CMD     0x98
#define   EDU_DMA_RUN           0x1
#define   EDU_DMA_TO_RAM        0x2     /* direction: device buffer -> RAM */
#define   EDU_DMA_IRQ           0x4

#define EDU_IRQ_FACT        0x001
#define EDU_IRQ_DMA         0x100
#define EDU_DEV_BUF         0x40000     /* device-internal DMA buffer address */
#define EDU_DEV_BUF_SIZE    4096

struct edu {
	struct pci_dev *pdev;
	void __iomem *bar0;
	int irq;
	struct mutex lock;              /* one operation at a time */
	struct completion fact_done;
	struct completion dma_done;
	u32 irq_count;
	struct miscdevice misc;
};

static irqreturn_t edu_irq(int irq, void *data)
{
	struct edu *edu = data;
	u32 st = ioread32(edu->bar0 + EDU_REG_IRQ_STATUS);

	if (!st)
		return IRQ_NONE;            /* INTx may be shared: not ours */

	/* acknowledge first, so a new event can't be lost */
	iowrite32(st, edu->bar0 + EDU_REG_IRQ_ACK);
	edu->irq_count++;
	if (st & EDU_IRQ_FACT)
		complete(&edu->fact_done);
	if (st & EDU_IRQ_DMA)
		complete(&edu->dma_done);
	return IRQ_HANDLED;
}

static int edu_factorial(struct edu *edu, u32 n, u32 *out)
{
	reinit_completion(&edu->fact_done);
	iowrite32(EDU_STATUS_IRQFACT, edu->bar0 + EDU_REG_STATUS);
	iowrite32(n, edu->bar0 + EDU_REG_FACT);         /* starts the computation */
	if (!wait_for_completion_timeout(&edu->fact_done, msecs_to_jiffies(1000)))
		return -ETIMEDOUT;
	*out = ioread32(edu->bar0 + EDU_REG_FACT);
	return 0;
}

/* run one edu DMA and wait for its interrupt */
static int edu_dma(struct edu *edu, u64 src, u64 dst, u32 len, bool to_ram)
{
	reinit_completion(&edu->dma_done);
	lo_hi_writeq(src, edu->bar0 + EDU_REG_DMA_SRC);
	lo_hi_writeq(dst, edu->bar0 + EDU_REG_DMA_DST);
	lo_hi_writeq(len, edu->bar0 + EDU_REG_DMA_CNT);
	iowrite32(EDU_DMA_RUN | EDU_DMA_IRQ | (to_ram ? EDU_DMA_TO_RAM : 0),
		  edu->bar0 + EDU_REG_DMA_CMD);
	if (!wait_for_completion_timeout(&edu->dma_done, msecs_to_jiffies(1000)))
		return -ETIMEDOUT;
	return 0;
}

/*
 * DMA round trip: fill buffer A with a pattern, DMA it into the device,
 * DMA it back out into buffer B, compare. Proves both DMA directions work.
 */
static int edu_dma_roundtrip(struct edu *edu, u32 len, u32 *mismatches)
{
	struct device *dev = &edu->pdev->dev;
	dma_addr_t a_dma, b_dma;
	u8 *a, *b;
	u32 i, bad = 0;
	int ret;

	if (!len || len > EDU_DEV_BUF_SIZE)
		return -EINVAL;

	a = dma_alloc_coherent(dev, len, &a_dma, GFP_KERNEL);
	b = dma_alloc_coherent(dev, len, &b_dma, GFP_KERNEL);
	if (!a || !b) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < len; i++)
		a[i] = (u8)(i * 7 + 3);
	memset(b, 0, len);

	ret = edu_dma(edu, a_dma, EDU_DEV_BUF, len, false);   /* RAM -> device */
	if (ret)
		goto out;
	ret = edu_dma(edu, EDU_DEV_BUF, b_dma, len, true);    /* device -> RAM */
	if (ret)
		goto out;

	for (i = 0; i < len; i++)
		bad += a[i] != b[i];
	*mismatches = bad;
out:
	if (a)
		dma_free_coherent(dev, len, a, a_dma);
	if (b)
		dma_free_coherent(dev, len, b, b_dma);
	return ret;
}

static long edu_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct edu *edu = container_of(f->private_data, struct edu, misc);
	void __user *uarg = (void __user *)arg;
	int ret = 0;

	mutex_lock(&edu->lock);
	switch (cmd) {
	case EDU_IOC_INFO: {
		struct edu_info info = {
			.id = ioread32(edu->bar0 + EDU_REG_ID),
			.irq_count = edu->irq_count,
			.msi = edu->pdev->msi_enabled,
		};
		iowrite32(0x12345678, edu->bar0 + EDU_REG_LIVE);
		info.liveness = ioread32(edu->bar0 + EDU_REG_LIVE);
		if (copy_to_user(uarg, &info, sizeof(info)))
			ret = -EFAULT;
		break;
	}
	case EDU_IOC_FACTORIAL: {
		struct edu_fact fa;

		if (copy_from_user(&fa, uarg, sizeof(fa))) {
			ret = -EFAULT;
			break;
		}
		ret = edu_factorial(edu, fa.n, &fa.result);
		if (!ret && copy_to_user(uarg, &fa, sizeof(fa)))
			ret = -EFAULT;
		break;
	}
	case EDU_IOC_DMA_TEST: {
		struct edu_dma_test dt;

		if (copy_from_user(&dt, uarg, sizeof(dt))) {
			ret = -EFAULT;
			break;
		}
		ret = edu_dma_roundtrip(edu, dt.len, &dt.mismatches);
		if (!ret && copy_to_user(uarg, &dt, sizeof(dt)))
			ret = -EFAULT;
		break;
	}
	default:
		ret = -ENOTTY;
	}
	mutex_unlock(&edu->lock);
	return ret;
}

static const struct file_operations edu_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = edu_ioctl,
};

static int edu_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct edu *edu;
	u32 devid;
	int ret;

	edu = devm_kzalloc(&pdev->dev, sizeof(*edu), GFP_KERNEL);
	if (!edu)
		return -ENOMEM;
	edu->pdev = pdev;
	mutex_init(&edu->lock);
	init_completion(&edu->fact_done);
	init_completion(&edu->dma_done);
	pci_set_drvdata(pdev, edu);

	/* 1. enable the device: sets Memory Space Enable in COMMAND */
	ret = pcim_enable_device(pdev);
	if (ret)
		return ret;

	/* 2. claim and map BAR0 */
	ret = pcim_iomap_regions(pdev, BIT(0), "edu");
	if (ret)
		return ret;
	edu->bar0 = pcim_iomap_table(pdev)[0];

	devid = ioread32(edu->bar0 + EDU_REG_ID);
	dev_info(&pdev->dev, "edu id 0x%08x (v%u.%u), BAR0 at %pR\n",
		 devid, devid >> 24, (devid >> 16) & 0xff, &pdev->resource[0]);

	/* 3. DMA: tell the kernel this device only drives 28 address bits */
	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(28));
	if (ret) {
		dev_err(&pdev->dev, "no usable 28-bit DMA\n");
		return ret;
	}
	/* 4. allow the device to issue its own memory requests (DMA, MSI) */
	pci_set_master(pdev);

	/* 5. interrupts: prefer MSI, fall back to legacy INTx */
	ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI | PCI_IRQ_INTX);
	if (ret < 0)
		return ret;
	edu->irq = pci_irq_vector(pdev, 0);
	ret = devm_request_irq(&pdev->dev, edu->irq, edu_irq,
			       pdev->msi_enabled ? 0 : IRQF_SHARED, "edu", edu);
	if (ret)
		goto err_vec;
	dev_info(&pdev->dev, "using %s, irq %d\n",
		 pdev->msi_enabled ? "MSI" : "INTx", edu->irq);

	/* 6. user-space interface */
	edu->misc.minor = MISC_DYNAMIC_MINOR;
	edu->misc.name = "edu";
	edu->misc.fops = &edu_fops;
	edu->misc.parent = &pdev->dev;
	ret = misc_register(&edu->misc);
	if (ret)
		goto err_vec;
	return 0;

err_vec:
	pci_free_irq_vectors(pdev);
	return ret;
}

static void edu_remove(struct pci_dev *pdev)
{
	struct edu *edu = pci_get_drvdata(pdev);

	misc_deregister(&edu->misc);
	devm_free_irq(&pdev->dev, edu->irq, edu);
	pci_free_irq_vectors(pdev);
	/* pcim_* handles unmapping, releasing regions, disabling the device */
}

static const struct pci_device_id edu_ids[] = {
	{ PCI_DEVICE(EDU_VENDOR, EDU_DEVICE) },
	{ }
};
MODULE_DEVICE_TABLE(pci, edu_ids);

static struct pci_driver edu_driver = {
	.name = "edu",
	.id_table = edu_ids,
	.probe = edu_probe,
	.remove = edu_remove,
};
module_pci_driver(edu_driver);

MODULE_DESCRIPTION("Driver for the QEMU edu PCI device (learning)");
MODULE_LICENSE("GPL");
