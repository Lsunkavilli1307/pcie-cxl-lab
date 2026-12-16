/*
 * boot.c - A/B firmware slots with trial boot and automatic rollback.
 *
 * Shared by the bootloader (boot_select) and the application (boot_confirm,
 * fwupd). The boot configuration is an append-only log of small records in
 * its own flash area: writing a new record never erases the previous one,
 * so a power cut during an update can't leave the device unbootable.
 *
 *   update:   app writes new image into the INACTIVE slot, verifies CRC,
 *             appends {pending = new slot, trial = 0}, reboots
 *   boot:     bootloader sees pending -> trial++ (persisted) -> boots it
 *   good:     app (or host) confirms -> {active = new slot, pending = none}
 *   bad:      image hangs/crashes -> watchdog reset -> trial++ ... after
 *             BOOT_MAX_TRIALS the bootloader drops `pending` and boots the
 *             old, known-good slot again (rollback)
 */
#include <string.h>
#include "rt.h"

#define BCFG_MAGIC  0x47464342u     /* "BCFG" */
#define REC_SIZE    sizeof(struct boot_rec)

_Static_assert(sizeof(struct boot_rec) == 32, "boot record must be 32 bytes");
_Static_assert(sizeof(struct img_hdr) == 32, "image header fields are 32 bytes");

int img_check(uint32_t base, const struct img_hdr **out)
{
	const struct img_hdr *h = (const struct img_hdr *)hal_flash_ptr(base);

	if (h->magic != IMG_MAGIC || h->hdr_size != IMG_HDR_SIZE)
		return RT_FWUPD_ERR_MAGIC;
	if (crc32_buf(h, offsetof(struct img_hdr, hdr_crc)) != h->hdr_crc)
		return RT_FWUPD_ERR_CRC;
	if (h->payload_size > SLOT_SIZE - IMG_HDR_SIZE)
		return RT_FWUPD_ERR_SIZE;
	if (h->load_addr != base)               /* linked for the other slot */
		return RT_FWUPD_ERR_MAGIC;
	if (crc32_buf(hal_flash_ptr(base + IMG_HDR_SIZE), h->payload_size) != h->payload_crc)
		return RT_FWUPD_ERR_CRC;
	if (out)
		*out = h;
	return 0;
}

static bool rec_valid(const struct boot_rec *r)
{
	return r->magic == BCFG_MAGIC && crc32_buf(r, offsetof(struct boot_rec, crc)) == r->crc;
}

/* find the newest valid record; returns its index or -1, and the first free index */
static int scan(struct boot_rec *latest, int *free_idx)
{
	int best = -1;
	*free_idx = -1;
	for (unsigned i = 0; i < BOOTCFG_SIZE / REC_SIZE; i++) {
		const struct boot_rec *r = (const struct boot_rec *)hal_flash_ptr(BOOTCFG_ADDR + i * REC_SIZE);
		if (r->magic == 0xffffffffu) {      /* erased: end of the log */
			*free_idx = (int)i;
			break;
		}
		if (rec_valid(r) && (best < 0 || r->seq > latest->seq)) {
			*latest = *r;
			best = (int)i;
		}
	}
	return best;
}

int bootcfg_read(struct boot_rec *r)
{
	int free_idx;

	if (scan(r, &free_idx) < 0) {           /* factory state */
		memset(r, 0, sizeof(*r));
		r->active = 0;
		r->pending = BOOT_NO_SLOT;
		r->booted = 0;
	}
	return 0;
}

int bootcfg_write(struct boot_rec *r)
{
	struct boot_rec tmp;
	int free_idx;

	scan(&tmp, &free_idx);
	if (free_idx < 0) {                     /* log full: start over */
		if (hal_flash_erase(BOOTCFG_ADDR, BOOTCFG_SIZE))
			return -1;
		free_idx = 0;
	}
	r->magic = BCFG_MAGIC;
	r->seq++;
	r->crc = crc32_buf(r, offsetof(struct boot_rec, crc));
	return hal_flash_write(BOOTCFG_ADDR + (uint32_t)free_idx * REC_SIZE, r, REC_SIZE);
}

int boot_select(struct boot_rec *r)
{
	int slot;

	bootcfg_read(r);
	r->boot_count++;
	r->flags = 0;
	if (r->pending != BOOT_NO_SLOT) {
		if (r->trial >= BOOT_MAX_TRIALS || img_check(slot_addr(r->pending), NULL)) {
			r->flags |= BOOT_F_ROLLED_BACK;     /* trial image failed: forget it */
			r->pending = BOOT_NO_SLOT;
			r->trial = 0;
			slot = r->active;
		} else {
			r->trial++;                         /* persisted BEFORE we jump */
			slot = r->pending;
		}
	} else {
		slot = r->active;
	}
	if (img_check(slot_addr(slot), NULL)) {
		slot = !slot;                           /* last resort: the other slot */
		if (img_check(slot_addr(slot), NULL))
			return -1;                      /* nothing bootable */
		r->active = (uint8_t)slot;
	}
	r->booted = (uint32_t)slot;
	if (bootcfg_write(r))
		return -1;
	return slot;
}

int boot_confirm(void)
{
	struct boot_rec r;

	bootcfg_read(&r);
	if (r.pending == BOOT_NO_SLOT || r.pending != r.booted)
		return 0;                               /* nothing on trial */
	r.active = r.pending;
	r.pending = BOOT_NO_SLOT;
	r.trial = 0;
	r.flags = 0;
	return bootcfg_write(&r);
}
