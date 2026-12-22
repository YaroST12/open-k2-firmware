/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Yaraslau Furman
 */
/* Linker script for WITRN K2 (Artery AT32F403AVGT7)
 * The bootloader resides at 0x08000000 - 0x08003800 (14 KB)
 * Application begins at 0x08003800
 *
 * Fixed K2 hardware offsets:
 * 0x08003800: Vector table (SP & Reset Vector)
 * 0x08004000: Firmware Version Word (Offset 2048)
 * 0x08004010: Model Identification Signature "K200" (Offset 2064, checked by bootloader)
 * 0x08004400: Bootloader DFU Commit Marker (Offset 3072)
 * 0x08004404: Application Code (.text, .rodata); its first 48 bytes are the "K2FW" version record (.fwid)
 */

ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08003800, LENGTH = 798K  /* ends 0x080CB000: littlefs region (k2/drivers/flash.hpp) sits above the code */
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 96K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);

/* The application flash region, for the memory readout (src/drivers/memstat.cpp): where it starts and where it ends. */
_flash_start = ORIGIN(FLASH);
_flash_end = ORIGIN(FLASH) + LENGTH(FLASH);

SECTIONS
{
  /* The boot layout fixes four words and leaves 1744 B free after the vector table and 1000 B between the model word and
   * the commit slot. Constant tables of fixed size fill them (both gaps are inside the zero-wait window). Names match the
   * section of each table; one that grows past its gap fails the link with a section overlap: swap it for another. */
  .isr_vector ORIGIN(FLASH) :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
    *(.rodata.font_48)                       /* the 48 px digits */
    *(.rodata._ZN2k24ufcs7kFieldsE*)         /* the UFCS field table */
  } > FLASH

  .meta_version 0x08004000 :
  {
    . = ALIGN(4);
    KEEP(*(.meta_version))
  } > FLASH

  .meta_model 0x08004010 :
  {
    . = ALIGN(4);
    KEEP(*(.meta_model))
    . = ALIGN(4);
    *(.rodata._ZN2k27strpack5table5kPairE*)  /* the packed-string pair table */
    *(.rodata._ZN2k22pd2mi*8kSha256KE*)      /* SHA-256 round constants */
    *(.rodata.k2_webusb_msos0 .rodata.k2_webusb_msos1)
    *(.rodata.ECC_CODEWORDS_PER_BLOCK .rodata.ECC_CODEWORDS_PER_BLOCK.* .rodata.NUM_ERROR_CORRECTION_BLOCKS .rodata.NUM_ERROR_CORRECTION_BLOCKS.*)
  } > FLASH

  .meta_commit 0x08004400 :
  {
    . = ALIGN(4);
    KEEP(*(.meta_commit))
  } > FLASH

  .text 0x08004404 :
  {
    . = ALIGN(4);
    KEEP(*(.fwid))          /* 48-byte "K2FW" version record at 0x08004404 (src/core/version.cpp) */

    /* Hot block: code that must run with zero flash wait states, whatever the profile says. The AT32F403A flash is
     * zero-wait only below 0x08040000 (first 256 KB). tools/zw_place.py writes $(BUILD_DIR)/zw_pins.ld from the P entries
     * of tools/zw_hot.txt (deadline code: FUSB302 I/O and interrupt path, PD message and timer handling, fast-charge
     * edges), the tier-0 interrupt closure and their lambdas; the tables below follow (PC samples cannot see data reads).
     * `__hot_end` must stay <= 0x08040000; tools/gate.py (step "hot") reports the size and the ASSERT below stops the link. */
    __hot_start = .;
    /* K2_HOT_BLOCK_BEGIN: the Makefile drops everything up to the matching END marker for K2_HOT_BLOCK=0 builds */
    INCLUDE zw_pins.ld
    /* K2_SELFTEST=1 window canaries (math_selftest.cpp ws_fast, rd_fast): the checks fail unless they run zero-wait */
    *(.text.hot.selftest_probe_ws .text.hot.selftest_probe_rd)
    /* UI fonts and 12x12 icon table (zero-wait reads speed up glyph decode and badge paints) */
    *(.rodata._ZN2k29kIconBitsE*)
    *(.rodata._ZN2k27font_12E* .rodata._ZN2k27font_16E* .rodata._ZN2k27font_24E* .rodata._ZN2k27font_48E* .rodata._ZN2k27font_64E*)
    *(.rodata.font_*)
    *(.rodata.hot .rodata.hot.*)
    /* Constants an interrupt handler reads: kept off bank 2, so a bank-2 erase or program with interrupts on
       (k2::flash::set_irq_wait) never stalls or faults a handler on them (USB class table, the load's cut-off pin). */
    *(.rodata._usbd_driver .rodata._ZN2k24pins8load_pwmE)
    /* K2_HOT_BLOCK_END */
    . = ALIGN(4);
    __hot_end = .;

    /* K2_ZWTEST=1 study builds: one reserved 2 KB page of the window, taken from the fill below (src/core/zw_test.cpp; empty
     * in every other build, so no padding there either) */
    KEEP(*(.zw_page))
    KEEP(*(.zw_loops_w))
    __zw_page_end = .;

    /* Zero-wait fill: the sampled code of tools/zw_hot.txt (H lines), hottest per byte first ($(BUILD_DIR)/zw_fill.ld, written
     * by tools/zw_place.py). Nothing else is placed here by name: code the list does not name runs past the window. The gate
     * (step "hot") fails when a listed function lies past 0x08040000. */
    __hot_fill_start = .;
    /* K2_HOT_FILL_BEGIN: dropped with the hot block for K2_HOT_BLOCK=0 builds */
    INCLUDE zw_fill.ld
    /* Room for the selftest image's check bodies (docs/dev/MATH_SELFTEST.md): that image copies this window's functions at their
     * addresses and puts the deadline bodies in what is left before the one crossing 0x08040000, which is a few bytes by
     * chance. The code after the list moves 1280 B later (unlisted code: past the window by its heat), unless the
     * fill already reaches the window end. 1280 B fits pd_sink + ufcs_codec (about 1190 B) but not pd_codec (1172 B), whose
     * baseline was taken past the window; more room would move it in and change its cycles. */
    /* The room holds the USB-IF vendor name tables (the selftest image keeps them elsewhere), padded to 0x500 */
    __zw_room = .;
    *(.rodata._ZN2k22pd12vendor_table*)
    . = (__zw_room + 0x500 <= 0x08040000) ? MAX(., __zw_room + 0x500) : .;
    /* K2_HOT_FILL_END */
    __hot_fill_end = .;

    /* Selftest probes of the other memories (src/core/math_selftest.cpp ws_b1/rd_b1/ws_ram; empty unless K2_SELFTEST=1): the
     * fill above always runs on past 0x08040000, so these sit in bank 1 past the window (the checks fail if not). */
    KEEP(*(.ws_probe_b1))
    KEEP(*(.zw_loops_b1))
    KEEP(*(.ws_probe_b1.data))
    KEEP(*(.ws_ramcode))
    __ws_ramcode_end = .;

    *(.text)
    *(.text*)
    *(.rodata)
    *(.rodata*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    /* Placement canary (src/core/math_selftest.cpp, ws_slow): one function pinned at the far end of .text so it
     * always runs from the wait-state region; the ASSERT below keeps it past the zero-wait window. */
    . = ALIGN(4);
    __cold_probe_start = .;
    KEEP(*(.cold_probe))
    KEEP(*(.cold_probe.data))   /* the data-read canary's table (math_selftest.cpp, rd_slow) */
    . = ALIGN(4);
    _etext = .;
  } > FLASH

  /* Packed constant strings (include/k2/core/strpack.hpp): separate output section so SHF_MERGE|SHF_STRINGS
   * tail-merges packed strings only with each other and never merges them into .rodata.str1.1 outside the bounds. */
  .k2_strpack :
  {
    __start_k2_strpack = .;
    *(k2_strpack k2_strpack.*)
    __stop_k2_strpack = .;
    . = ALIGN(4);
  } > FLASH

  /* C++ static constructors: Reset_Handler walks these after .bss is zeroed, before main */
  .preinit_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  } > FLASH

  .init_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
    KEEP(*(.init_array EXCLUDE_FILE(*crtbegin.o *crtbegin?.o *crtend.o *crtend?.o) .ctors))
    PROVIDE_HIDDEN (__init_array_end = .);
  } > FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    /* RAM-resident code (flash programming): runs while the flash bank is busy */
    *(.ramfunc)
    *(.ramfunc.*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH

  /* Zeroed RAM starts here: the USB-mode overlay first, then .bss (Reset_Handler zeroes both); .noinit follows .bss. */
  . = ALIGN(8);
  _sbss = .;
  __bss_start__ = _sbss;

  /* Tenants that never hold the region at the same time share RAM (k2/drivers/mode_ram.hpp); each claims the
     region before touching it. Only buffers that nothing touches outside their own tenant belong here:
     TinyUSB's ncm_interface is reset by tud_init() in every mode and stays in .bss.
     The .mode_net patterns match by object name under any build directory (build/, build-net/). A default
     build (K2_NET=0, Makefile) has none of those objects: .mode_net is empty and the overlay is as large as
     its next member, .mode_sniff. */
  OVERLAY : NOCROSSREFS
  {
    .mode_net
    {
      */lwip/*(.bss .bss.*)
      *ncm_device.o(.bss.ncm_epbuf)
      *dhserver.o(.bss .bss.*)
      */http_server.o(.bss .bss.*)
      */net.o(.bss .bss.*)
      . = ALIGN(8);
    }
    .mode_sniff
    {
      *(.bss.mode_sniff)
      . = ALIGN(8);
    }
    .mode_trans
    {
      *(.bss.mode_trans)
      . = ALIGN(8);
    }
  } > RAM

  .bss :
  {
    . = ALIGN(4);
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } > RAM

  /* Not zeroed at reset (NOLOAD, above _ebss where Reset_Handler's zero loop stops): the SRAM retention probe
     (src/core/rd_comeback.cpp), the Black Box ring and captures (src/pd/pdtrace.cpp), the battery recorder checkpoint.
     They survive a warm reset and whatever dark SRAM itself survives; each carries its own magic/check.
     It sits above .bss, never right after .data: the bootloader runs on every reset and zeroes its own RAM below
     0x20000660 (its stack top), so a .noinit there reads 0 after any reset (2026-12-12). Asserted below and by the gate.
     sysreset::wipe_and_reset (the DFU entry) zeroes all of SRAM, so a reflashed K2 never carries one. */
  .noinit (NOLOAD) :
  {
    . = ALIGN(8);
    _snoinit = .;
    *(.noinit)
    *(.noinit*)
    . = ALIGN(8);
    _enoinit = .;
  } > RAM

  /* No heap is used (nothing calls malloc). `end`/`_end` are kept for newlib's _sbrk reference.
     *
     * Stacks (nothing here is loaded or zeroed; Reset_Handler paints them):
     *   .stack_guard  0x80 bytes, 128-aligned, directly above .noinit: an MPU no-access region (src/core/fault.cpp)
     *                 so a stack overflow faults instead of corrupting .bss
     *   PSP stack     _eguard.._psp_top: the application stack (main loop, UI, drivers); thread mode runs on PSP
     *                 and grows down from _psp_top
     *   .msp_stack    _psp_top.._estack: exceptions (ISRs, [FAULT] handler); MSP starts at _estack, so a fault
     *                 taken after the application stack overflowed still has a stack of its own
     * The gate (tools/gate.py) checks the PSP stack (_psp_top - _eguard) against the worst call depth and
     * .msp_stack against the nested ISRs plus the fault path taken inside them. */
  PROVIDE ( end = _enoinit );
  PROVIDE ( _end = _enoinit );

  /* MSP need (tools/gate.py): nested ISRs 540 + exception frame 104 + [FAULT] handler 568 + margin 64 = 1276 B, with the
     SuperVOOC edge/timer hooks and the USB SOF call resolved (tools/stack_depth.py). 1344 = that + 64 B, 8-aligned; the
     692 B ISR path (a Summary temporary, ae6f5c38) is gone, and a deeper one fails the gate. 1664 -> 1344 (2026-12-13):
     the 320 B go to the PSP. */
  _msp_size = 1344;
  _psp_top = _estack - _msp_size;

  .stack_guard (NOLOAD) : ALIGN(128)
  {
    _sguard = .;
    . = . + 0x80;
    _eguard = .;
  } > RAM

  .msp_stack _psp_top (NOLOAD) :
  {
    . = . + _msp_size;
  } > RAM

  /* -fno-exceptions: discard ARM unwind tables that libgcc/newlib objects may emit. */
  /DISCARD/ :
  {
    *(.ARM.exidx*)
    *(.ARM.extab*)
  }

  ASSERT(__hot_end <= 0x08040000, "hot block (K2_HOT) overflows the zero-wait flash window (0x08000000..0x0803FFFF)")
  ASSERT((DEFINED(__zw_match_end) ? __zw_match_end : 0) <= 0x08040000, "K2_SELFTEST=1 image: the shipping image's zero-wait fill (tools/zw_place.py --match) does not fit the window, so measured code would run with wait states")
  ASSERT(__zw_page_end <= 0x08040000, "the K2_ZWTEST page (.zw_page) is not inside the zero-wait window")
  ASSERT(__cold_probe_start >= 0x08040000, "cold probe (.cold_probe) landed inside the zero-wait window: the placement canary would measure nothing")
  ASSERT(_snoinit >= ORIGIN(RAM) + 0x660, ".noinit inside the RAM the bootloader zeroes at every reset (below 0x20000660)")
  ASSERT(_eguard <= _psp_top, "RAM overflow: .bss reaches the application stack")
  ASSERT(_psp_top + _msp_size == _estack, "MSP stack does not end at _estack")
}
