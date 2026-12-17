/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * XRAM code overlay directory and loader interface.
 */
#ifndef HAL_OVERLAY_H
#define HAL_OVERLAY_H

#include <stdbool.h>
#include <stdint.h>

#define OVL_RUN_ADDR     0x4500u
#define OVL_MAX_SIZE     0x5F00u /* 23.75 KB */
#define OVL_DIR_XRAM     0x000000UL

typedef enum {
    OVL_ID_MENU     = 0,
    OVL_ID_SHOP     = 1,
    OVL_ID_PLAY     = 2,
    OVL_ID_LOADER   = 3,
    OVL_ID_DESTRUCT = 4,
    OVL_ID_EXTRAS   = 5,
    OVL_ID_COUNT    = 6,
    OVL_ID_NONE     = 0xFF
} ovl_id_t;

typedef struct __attribute__((packed)) {
    uint32_t xram_addr;
    uint16_t length;
    uint16_t reserved;
} ovl_dir_entry_t;

/* Section placement helpers for overlay functions/constants */
#define SEC_OVL_MENU_ENTRY     __attribute__((section(".ovl_menu.entry"), noinline))
#define SEC_OVL_MENU           __attribute__((section(".ovl_menu")))
#define SEC_OVL_SHOP_ENTRY     __attribute__((section(".ovl_shop.entry"), noinline))
#define SEC_OVL_SHOP           __attribute__((section(".ovl_shop")))
#define SEC_OVL_PLAY_ENTRY     __attribute__((section(".ovl_play.entry"), noinline))
#define SEC_OVL_PLAY           __attribute__((section(".ovl_play")))
#define SEC_OVL_LOADER_ENTRY   __attribute__((section(".ovl_loader.entry"), noinline))
#define SEC_OVL_LOADER         __attribute__((section(".ovl_loader")))
#define SEC_OVL_DESTRUCT_ENTRY __attribute__((section(".ovl_destruct.entry"), noinline))
#define SEC_OVL_DESTRUCT       __attribute__((section(".ovl_destruct")))
#define SEC_OVL_EXTRAS_ENTRY   __attribute__((section(".ovl_extras.entry"), noinline))
#define SEC_OVL_EXTRAS         __attribute__((section(".ovl_extras")))

/* Loads the overlay into $4000-$9FFF from XRAM via REU DMA if not already active. */
bool ovl_load(ovl_id_t id);
ovl_id_t ovl_current(void);

#endif /* HAL_OVERLAY_H */
