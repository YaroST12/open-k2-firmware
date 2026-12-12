// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
/* Minimal stand-in for Artery's at32f403a_407.h (CMSIS device header).
 *
 * TinyUSB's fsdev_at32.h includes this header for four things only:
 * APB1PERIPH_BASE, IRQn_Type, NVIC_EnableIRQ/NVIC_DisableIRQ and the
 * CRM->intmap_bit.usbintmap flag. This tree has no vendor SDK, so those are
 * provided here instead of importing ~MB of BSP headers.
 *
 * The K2 vector table (src/startup.c) wires the shared USB/CAN vectors
 * (IRQ 19, 20) and USBWakeUp (IRQ 42). The USB interrupt remap
 * (CRM INTMAP.USBINTMAP) is never enabled, so the remap IRQs below are never
 * reached; usbintmap is a constant 0.
 */
#ifndef AT32F403A_407_SHIM_H
#define AT32F403A_407_SHIM_H

#include <stdint.h>

#define APB1PERIPH_BASE 0x40000000UL

typedef enum {
    EXTI2_IRQn            = 8,
    USBFS_H_CAN1_TX_IRQn  = 19,
    USBFS_L_CAN1_RX0_IRQn = 20,
    EXTI9_5_IRQn          = 23,
    EXTI15_10_IRQn        = 40,
    USBFSWakeUp_IRQn      = 42,
    TMR6_GLOBAL_IRQn      = 54,
    TMR7_GLOBAL_IRQn      = 55,
    /* Remapped USB IRQs: unused, see above. */
    USBFS_MAPH_IRQn       = 19,
    USBFS_MAPL_IRQn       = 20,
} IRQn_Type;

#define K2_NVIC_ISER(n) (*(volatile uint32_t *)(0xE000E100UL + 4UL * (uint32_t)(n)))
#define K2_NVIC_ICER(n) (*(volatile uint32_t *)(0xE000E180UL + 4UL * (uint32_t)(n)))
#define K2_NVIC_IPR(n)  (*(volatile uint8_t  *)(0xE000E400UL + (uint32_t)(n)))
#define K2_SCB_AIRCR    (*(volatile uint32_t *)(0xE000ED0CUL))
#define K2_SCB_SHPR3    (*(volatile uint32_t *)(0xE000ED20UL))

static inline void NVIC_EnableIRQ(IRQn_Type irq) {
    K2_NVIC_ISER((uint32_t)irq >> 5) = 1UL << ((uint32_t)irq & 31U);
}

static inline void NVIC_DisableIRQ(IRQn_Type irq) {
    K2_NVIC_ICER((uint32_t)irq >> 5) = 1UL << ((uint32_t)irq & 31U);
}

/* AT32F403A implements 4 NVIC priority bits in the upper nibble [7:4]. */
static inline void NVIC_SetPriority(IRQn_Type irq, uint32_t priority) {
    K2_NVIC_IPR((uint32_t)irq) = (uint8_t)(((priority & 0x0FUL) << 4) & 0xFFU);
}

static inline void k2_set_systick_priority(uint32_t priority) {
    uint32_t shpr3 = K2_SCB_SHPR3;
    shpr3 = (shpr3 & 0x00FFFFFFUL) | (((priority & 0x0FUL) << 4) << 24);
    K2_SCB_SHPR3 = shpr3;
}

static inline void k2_set_priority_grouping(uint32_t prigroup) {
    uint32_t aircr = K2_SCB_AIRCR;
    aircr = (aircr & 0x0000F8FFUL) | 0x05FA0000UL | ((prigroup & 7UL) << 8);
    K2_SCB_AIRCR = aircr;
    __asm volatile("dsb" ::: "memory");
}

typedef struct {
    struct { uint32_t usbintmap; } intmap_bit;
} k2_crm_shim_t;

static const k2_crm_shim_t k2_crm_shim = { { 0 } };
#define CRM (&k2_crm_shim)

#endif /* AT32F403A_407_SHIM_H */
