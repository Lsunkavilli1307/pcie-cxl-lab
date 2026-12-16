/* crc32.c - IEEE 802.3 CRC-32 (same result as zlib.crc32), bitwise: small flash footprint.
 * Kept in its own file so the bootloader can link it without the rest of the core. */
#include "rt.h"

uint32_t crc32_update(uint32_t crc, const void *p, size_t n)
{
	const uint8_t *b = p;
	uint32_t c = ~crc;

	while (n--) {
		c ^= *b++;
		for (int k = 0; k < 8; k++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
	}
	return ~c;
}
