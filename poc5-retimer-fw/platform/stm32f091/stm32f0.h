/*
 * stm32f0.h - the STM32F091 registers this firmware uses, written out by hand
 * from RM0091 (reference manual) so every bit is visible. No vendor HAL.
 */
#ifndef STM32F0_H
#define STM32F0_H
#include <stdint.h>

#define REG32(a)        (*(volatile uint32_t *)(a))
#define REG16(a)        (*(volatile uint16_t *)(a))
#define REG8(a)         (*(volatile uint8_t *)(a))

/* ---- RCC (reset and clock control) ---- */
#define RCC_BASE        0x40021000u
#define RCC_CR          REG32(RCC_BASE + 0x00)
#define RCC_CFGR        REG32(RCC_BASE + 0x04)
#define RCC_AHBENR      REG32(RCC_BASE + 0x14)
#define RCC_APB2ENR     REG32(RCC_BASE + 0x18)
#define RCC_APB1ENR     REG32(RCC_BASE + 0x1C)
#define RCC_CSR         REG32(RCC_BASE + 0x24)
#define RCC_CFGR3       REG32(RCC_BASE + 0x30)
#define RCC_CR2         REG32(RCC_BASE + 0x34)
#define   RCC_CR2_HSI48ON       (1u << 16)
#define   RCC_CR2_HSI48RDY      (1u << 17)
#define   RCC_CFGR_SW_HSI48     3u
#define   RCC_CFGR_SWS_MASK     (3u << 2)
#define   RCC_AHBENR_IOPA       (1u << 17)
#define   RCC_AHBENR_IOPB       (1u << 18)
#define   RCC_APB2ENR_SYSCFG    (1u << 0)
#define   RCC_APB1ENR_USART2    (1u << 17)
#define   RCC_APB1ENR_I2C1      (1u << 21)
#define   RCC_CSR_LSION         (1u << 0)
#define   RCC_CSR_LSIRDY        (1u << 1)

/* ---- FLASH interface ---- */
#define FLASH_R_BASE    0x40022000u
#define FLASH_ACR       REG32(FLASH_R_BASE + 0x00)
#define FLASH_KEYR      REG32(FLASH_R_BASE + 0x04)
#define FLASH_SR        REG32(FLASH_R_BASE + 0x0C)
#define FLASH_CR        REG32(FLASH_R_BASE + 0x10)
#define FLASH_AR        REG32(FLASH_R_BASE + 0x14)
#define   FLASH_ACR_LATENCY1    (1u << 0)
#define   FLASH_ACR_PRFTBE      (1u << 4)
#define   FLASH_SR_BSY          (1u << 0)
#define   FLASH_SR_PGERR        (1u << 2)
#define   FLASH_SR_WRPRTERR     (1u << 4)
#define   FLASH_SR_EOP          (1u << 5)
#define   FLASH_CR_PG           (1u << 0)
#define   FLASH_CR_PER          (1u << 1)
#define   FLASH_CR_STRT         (1u << 6)
#define   FLASH_CR_LOCK         (1u << 7)
#define FLASH_KEY1      0x45670123u
#define FLASH_KEY2      0xCDEF89ABu

/* ---- GPIO ---- */
#define GPIOA_BASE      0x48000000u
#define GPIOB_BASE      0x48000400u
#define GPIO_MODER(b)   REG32((b) + 0x00)
#define GPIO_OTYPER(b)  REG32((b) + 0x04)
#define GPIO_OSPEEDR(b) REG32((b) + 0x08)
#define GPIO_PUPDR(b)   REG32((b) + 0x0C)
#define GPIO_IDR(b)     REG32((b) + 0x10)
#define GPIO_ODR(b)     REG32((b) + 0x14)
#define GPIO_BSRR(b)    REG32((b) + 0x18)
#define GPIO_AFRL(b)    REG32((b) + 0x20)
#define GPIO_AFRH(b)    REG32((b) + 0x24)

/* ---- USART2 (ST-LINK virtual COM port on the Nucleo) ---- */
#define USART2_BASE     0x40004400u
#define USART_CR1(b)    REG32((b) + 0x00)
#define USART_BRR(b)    REG32((b) + 0x0C)
#define USART_ISR(b)    REG32((b) + 0x1C)
#define USART_TDR(b)    REG32((b) + 0x28)
#define   USART_CR1_UE          (1u << 0)
#define   USART_CR1_RE          (1u << 2)
#define   USART_CR1_TE          (1u << 3)
#define   USART_ISR_TXE         (1u << 7)
#define   USART_ISR_TC          (1u << 6)

/* ---- I2C1 ---- */
#define I2C1_BASE       0x40005400u
#define I2C_CR1(b)      REG32((b) + 0x00)
#define I2C_OAR1(b)     REG32((b) + 0x08)
#define I2C_TIMINGR(b)  REG32((b) + 0x10)
#define I2C_ISR(b)      REG32((b) + 0x18)
#define I2C_ICR(b)      REG32((b) + 0x1C)
#define I2C_RXDR(b)     REG32((b) + 0x24)
#define I2C_TXDR(b)     REG32((b) + 0x28)
#define   I2C_CR1_PE            (1u << 0)
#define   I2C_CR1_TXIE          (1u << 1)
#define   I2C_CR1_RXIE          (1u << 2)
#define   I2C_CR1_ADDRIE        (1u << 3)
#define   I2C_CR1_NACKIE        (1u << 4)
#define   I2C_CR1_STOPIE        (1u << 5)
#define   I2C_CR1_ERRIE         (1u << 7)
#define   I2C_OAR1_OA1EN        (1u << 15)
#define   I2C_ISR_TXE           (1u << 0)
#define   I2C_ISR_TXIS          (1u << 1)
#define   I2C_ISR_RXNE          (1u << 2)
#define   I2C_ISR_ADDR          (1u << 3)
#define   I2C_ISR_NACKF         (1u << 4)
#define   I2C_ISR_STOPF         (1u << 5)
#define   I2C_ISR_BERR          (1u << 8)
#define   I2C_ISR_ARLO          (1u << 9)
#define   I2C_ISR_OVR           (1u << 10)
#define   I2C_ISR_DIR           (1u << 16)  /* 1 = master reads (we transmit) */
#define   I2C_ICR_ADDRCF        (1u << 3)
#define   I2C_ICR_NACKCF        (1u << 4)
#define   I2C_ICR_STOPCF        (1u << 5)
#define   I2C_ICR_ERRS          ((1u << 8) | (1u << 9) | (1u << 10))

/* ---- SYSCFG: memory remap (Cortex-M0 has no VTOR!) ---- */
#define SYSCFG_BASE     0x40010000u
#define SYSCFG_CFGR1    REG32(SYSCFG_BASE + 0x00)
#define   SYSCFG_MEM_MODE_SRAM  3u

/* ---- IWDG (independent watchdog, LSI ~40 kHz) ---- */
#define IWDG_BASE       0x40003000u
#define IWDG_KR         REG32(IWDG_BASE + 0x00)
#define IWDG_PR         REG32(IWDG_BASE + 0x04)
#define IWDG_RLR        REG32(IWDG_BASE + 0x08)
#define IWDG_SR         REG32(IWDG_BASE + 0x0C)

/* ---- Cortex-M0 core ---- */
#define SYST_CSR        REG32(0xE000E010u)
#define SYST_RVR        REG32(0xE000E014u)
#define SYST_CVR        REG32(0xE000E018u)
#define NVIC_ISER       REG32(0xE000E100u)
#define NVIC_IPR(n)     REG32(0xE000E400u + 4 * ((n) / 4))
#define SCB_AIRCR       REG32(0xE000ED0Cu)
#define SCB_SHPR3       REG32(0xE000ED20u)

#define I2C1_IRQn       23
#define USART2_IRQn     28

static inline void nvic_set_prio(int irq, uint8_t prio)
{
	uint32_t shift = 8 * (irq % 4);
	NVIC_IPR(irq) = (NVIC_IPR(irq) & ~(0xffu << shift)) | ((uint32_t)prio << shift);
}

#endif
