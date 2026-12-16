/*
 * i2c_proto.c - byte-level I2C target protocol, shared by the STM32 ISR and
 * the simulator so the exact same code is exercised on the PC and on the board.
 *
 *  write transaction: [reg_hi][reg_lo] then 4 bytes per register (LE), auto-increment
 *  read transaction : a write of [reg_hi][reg_lo], repeated START, then the
 *                     target sends 4 bytes per register (LE), auto-increment
 *
 * A register value is latched when its first byte is sent (reads) and
 * committed only when all 4 bytes arrived (writes), so a 32-bit value is
 * never torn by the 1 ms tick running in between bytes.
 */
#include "rt.h"

static uint16_t reg;            /* current register address */
static uint8_t  nrx;            /* bytes received in this transaction */
static uint8_t  wbuf[4], wcnt;
static uint32_t rlatch;
static uint8_t  rcnt;

void i2c_proto_start(bool read)
{
	if (read) {
		rcnt = 0;
	} else {
		nrx = 0;
		wcnt = 0;
	}
}

void i2c_proto_rx(uint8_t b)
{
	if (nrx < 2) {
		reg = nrx == 0 ? (uint16_t)b << 8 : (uint16_t)(reg | b);
		nrx++;
		return;
	}
	wbuf[wcnt++] = b;
	if (wcnt == 4) {
		reg_write(reg, wbuf[0] | wbuf[1] << 8 | wbuf[2] << 16 | (uint32_t)wbuf[3] << 24);
		reg += 4;
		wcnt = 0;
	}
}

uint8_t i2c_proto_tx(void)
{
	if (rcnt == 0)
		rlatch = reg_read(reg);
	uint8_t b = (uint8_t)(rlatch >> (8 * rcnt));
	if (++rcnt == 4) {
		rcnt = 0;
		reg += 4;
	}
	return b;
}

void i2c_proto_stop(void)
{
	wcnt = 0;                   /* a partial register write is discarded */
}
