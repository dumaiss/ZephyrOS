; Constant ownership: mirror hardware.h values for assembly consumers; no
; storage or implicit I/O. Physical DAT pages are 8 KiB, eight entries per
; context. Device owners implement serialization, waits and failure handling;
; polling budgets are iterations, not unconditional elapsed-time guarantees.

; -----------------------------------------------------------------------------
; Zephyr-80 Mk2 hardware constants (assembly visible): the LS612 DAT mapper
; (architecture 2.7.2, 2.7.4).
;
; Sixteen 7-bit entries, the system bank (entries 0-7) and the working bank
; (entries 8-15), each translating one 8 KiB logical page; the control
; register selects the bank and enables mapping.  Peripheral constants
; below name the supported SIO, CTC, IOC, sound and video cards.
;
; Keep this file value-identical with hardware.h (parity-tested).
; -----------------------------------------------------------------------------

; --- Mapper ports ---

; Entry n is written at low I/O port n with I/O A15 = 0: OUT (n),A, or
; OUT (C),A with B = A, so the page is on both D0-D6 and A8-A14 (the
; entry inputs' wiring is open).
KOS_DAT_SYSTEM_PORT     = 0x00
KOS_DAT_WORKING_PORT    = 0x08
; The control register: BC = 800Fh, OUT (C),A (A15 = 1, low byte 0Fh).
KOS_DAT_CONTROL_PORT    = 0x800F

; --- Control register ---

KOS_DAT_BANK            = 0x01	; D0: 0 = system bank, 1 = working bank
KOS_DAT_MAP_ENABLE      = 0x02	; D1: 0 = pass (boot) view, 1 = mapped
KOS_DAT_CTL_SYSTEM      = 0x02	; mapped, system bank
KOS_DAT_CTL_WORKING     = 0x03	; mapped, working bank

; --- Pages ---

KOS_DAT_ENTRIES         = 8	; entries per bank, one per logical page
KOS_DAT_PAGE_SHIFT      = 13
KOS_DAT_PAGE_SIZE       = 0x2000
KOS_DAT_PAGE_MASK       = 0x7F
KOS_DAT_ROM_FIRST       = 0x00	; 00h-3Fh: the 512 KiB ROM
KOS_DAT_ROM_PAGES       = 0x40
KOS_DAT_SRAM_FIRST      = 0x40	; 40h-7Fh: the 512 KiB SRAM
KOS_DAT_SRAM_PAGES      = 0x40

; --- I/O ports ---

KOS_SIO0A_DATA          = 0x20
KOS_SIO0A_CTRL          = 0x21
KOS_SIO0B_DATA          = 0x22
KOS_SIO0B_CTRL          = 0x23
KOS_SIO0B_BAUD          = 115200
KOS_SIO1A_DATA          = 0x30
KOS_SIO1A_CTRL          = 0x31
KOS_SIO1B_DATA          = 0x32
KOS_SIO1B_CTRL          = 0x33
; --- CTC: one port per physical channel (see hardware.h for the board's
;     CS0/CS1 wiring: channel 1 answers 42h, channel 2 answers 41h) ---
KOS_CTC0_PORT           = 0x40
KOS_CTC1_PORT           = 0x42
KOS_CTC2_PORT           = 0x41
KOS_CTC3_PORT           = 0x43
; --- Afternoon Blend sound card: four SN76489 PSGs at E0h-E3h and a
;     DAC at E4h ---
KOS_SOUND_PSG0_PORT     = 0xE0
KOS_SOUND_PSG1_PORT     = 0xE1
KOS_SOUND_PSG2_PORT     = 0xE2
KOS_SOUND_PSG3_PORT     = 0xE3
KOS_SOUND_DAC_PORT      = 0xE4
KOS_SOUND_PSG_COUNT     = 4
KOS_SOUND_PSG_CLOCK_HZ  = 3579545
; --- the controller latches: reads in E0h-FFh; U6 (74HC138) wires only
;     A0, so an even port is pad 0 and an odd port pad 1 (FCh pad 0,
;     FFh pad 1) ---
KOS_JOY0_PORT           = 0xFC
KOS_JOY1_PORT           = 0xFF

; --- SIO RR0 status bits ---

KOS_SIO_RR0_RX_AVAILABLE = 0x01
KOS_SIO_RR0_TX_EMPTY     = 0x04
KOS_SIO_RR0_DCD          = 0x08
KOS_SIO_RR0_CTS          = 0x20
KOS_SIO_RR0_TX_UNDERRUN  = 0x40
KOS_SIO_TX_READY         = KOS_SIO_RR0_TX_EMPTY

; --- SIO register programming values (115200 8N1, polled) ---

KOS_SIO_WR_SELECT_WR1    = 0x01
KOS_SIO_WR_SELECT_WR3    = 0x03
KOS_SIO_WR_SELECT_WR4    = 0x04
KOS_SIO_WR_SELECT_WR5    = 0x05

KOS_SIO_WR0_CHANNEL_RESET       = 0x18
KOS_SIO_WR4_X16_1STOP_NOPARITY  = 0x44
KOS_SIO_WR3_RX8_NO_AUTO_ENABLES = 0xC1
KOS_SIO_WR5_TX8_DTR_RTS_ASSERT  = 0xEA
KOS_SIO_WR1_INT_DISABLED        = 0x00

; --- IOC command lane (SIO1/B, External Sync) ---------------------------
;
; Verified against the deployed Zephyr-80 host transport (level 08h) and
; its MCU peer.  Declarative register/status values, packet constants,
; polling budgets, scan/FIFO bounds, and link-level markers only: the
; mechanisms live in drivers/ioc/.  The MCU is the clock master; /DCDB is
; COMMAND_READY, /RTSB is the held "unacknowledged request" level, and
; /CTSB is the HID input doorbell.

KOS_IOC_CMD_READY_MASK      = 0x08
KOS_IOC_HID_DOORBELL_MASK   = 0x20

KOS_IOC_WR0_RESET_CHANNEL     = 0x18
KOS_IOC_WR0_RESET_EXT_STATUS  = 0x10
KOS_IOC_WR0_RESET_ERROR       = 0x30
KOS_IOC_WR0_RESET_EOM         = 0xC0

KOS_IOC_WR_SELECT_WR7       = 0x07

KOS_IOC_WR1_INT_WAIT_OFF    = 0x00

KOS_IOC_WR3_RX_OFF          = 0xC0
KOS_IOC_WR3_RX_HUNT         = 0xD1
KOS_IOC_WR3_RX_NO_HUNT      = 0xC1

KOS_IOC_WR4_EXTSYNC_X1      = 0x30

KOS_IOC_WR5_TX_RTS_OFF      = 0x68
KOS_IOC_WR5_TX_RTS_ON       = 0x6A
KOS_IOC_WR5_IDLE            = 0x00

KOS_IOC_WR7_UNDERRUN_FILL   = 0xFF

KOS_IOC_PACKET_SYNC0        = 0xA5
KOS_IOC_PACKET_SYNC1        = 0x5A
KOS_IOC_PACKET_FIXED_LEN    = 0x03
KOS_IOC_PACKET_CRC_BYTES    = 0x02
KOS_IOC_CMD_MAX_DATA        = 0x1A

KOS_IOC_SEND_TRAILER_BYTES  = 0x02
KOS_IOC_SEND_TRAILER_FILL   = 0xFF

KOS_IOC_CMD_READY_TIMEOUT   = 0xFFFF
KOS_IOC_CMD_READY_OUTER     = 0x08
KOS_IOC_CMD_BYTE_TIMEOUT    = 0xFFFF
KOS_IOC_CMD_BYTE_OUTER      = 0x08

KOS_IOC_CMD_REPLY_SCAN_LIMIT = 0xA0
KOS_IOC_RX_FIFO_DEPTH       = 0x03
KOS_IOC_RX_DRAIN_LIMIT      = 0x04

KOS_IOC_CMD_LINK_SYNC       = 0x0C
KOS_IOC_RSP_LINK_SYNC       = 0x8C
KOS_IOC_LINK_BRINGUP_TRIES  = 0x04

; --- IOC bulk lane (SIO1/A, External Sync) -----------------------------
;
; Ports 30h/31h.  Same common packet envelope and persistent External
; Sync as the command lane; DATA is 1-512 bytes.  The deployed pair runs
; with bulk DATA CRC bypassed on both sides; framing, marker, header and
; admission validation are never bypassed.  Values are the C pair of
; platform/zephyr80mk2/public/hardware.h; the parity tests compare every shared
; name.

KOS_IOC_WR0_RESET_RX_CRC    = 0x40
KOS_IOC_WR0_RESET_TX_CRC    = 0x80

KOS_IOC_WR_SELECT_WR6       = 0x06

KOS_IOC_WR3_BULK_RX_HUNT    = 0xD9
KOS_IOC_WR3_BULK_RX_NO_HUNT = 0xC9
KOS_IOC_WR3_BULK_TX         = 0xC1

KOS_IOC_WR5_BULK_RTS_ON     = 0xEB
KOS_IOC_WR5_BULK_RTS_OFF    = 0xE9
KOS_IOC_WR5_BULK_IDLE       = 0xE0

KOS_IOC_BULK_SYNC_FILL      = 0xAA

KOS_IOC_BULK_LEADIN         = 0x00
KOS_IOC_BULK_SCAN_LIMIT     = 0x08
KOS_IOC_BULK_MAX_LEN        = 512
KOS_IOC_BULK_UNDERRUN_GUARD = 128
KOS_IOC_BULK_CRC_BYPASS     = 1

; --- LunchCrema V9958 video (ports A0h-A4h) ----------------------------
;
; Direct-hardware GRAPHIC 6 settings verified on the physical Zephyr-80.
; Declarative port, latch, register and delay values only: every
; instruction sequence, loop and behavior lives in drivers/v9958/.
; Value-identical with the hardware.h pair (parity-tested).

KOS_V9958_DATA_PORT         = 0xA0
KOS_V9958_CMD_PORT          = 0xA1
KOS_V9958_PALETTE_PORT      = 0xA2
KOS_V9958_INDIRECT_PORT     = 0xA3
KOS_V9958_CONFIG_PORT       = 0xA4

KOS_V9958_CONFIG_INT_ROUTE  = 0x01
KOS_V9958_CONFIG_PORCH_OFF  = 0x02

KOS_V9958_REG_SELECT        = 0x80
KOS_V9958_STATUS2_CE        = 0x01

KOS_V9958_CMD_REGISTER_BASE  = 32
KOS_V9958_CMD_REGISTER_COUNT = 15

KOS_V9958_REG_R0            = 0
KOS_V9958_REG_R1            = 1
KOS_V9958_REG_R2            = 2
KOS_V9958_REG_R3            = 3
KOS_V9958_REG_R4            = 4
KOS_V9958_REG_R5            = 5
KOS_V9958_REG_R6            = 6
KOS_V9958_REG_R7            = 7
KOS_V9958_REG_R8            = 8
KOS_V9958_REG_R9            = 9
KOS_V9958_REG_R10           = 10
KOS_V9958_REG_R11           = 11
KOS_V9958_REG_R14           = 14
KOS_V9958_REG_R15           = 15
KOS_V9958_REG_R16           = 16
KOS_V9958_REG_R17           = 17
KOS_V9958_REG_R18           = 18
KOS_V9958_REG_R23           = 23
KOS_V9958_REG_R25           = 25
KOS_V9958_REG_R26           = 26
KOS_V9958_REG_R27           = 27
KOS_V9958_REG_R46           = 46

KOS_V9958_R0_G6             = 0x0A
KOS_V9958_R1_DISPLAY_OFF    = 0x00
KOS_V9958_R1_DISPLAY_ON     = 0x40
KOS_V9958_R2_G6             = 0x1F
KOS_V9958_R5_SPRITE_BASE    = 0xE4
KOS_V9958_R6_SPRITE_PATTERN = 0x3F
KOS_V9958_R7_BORDER         = 0x04
KOS_V9958_R8_64K_DRAM       = 0x08
KOS_V9958_R8_SPRITES_OFF    = 0x02
KOS_V9958_R9_212_INTERLACE  = 0x88
KOS_V9958_R11_SPRITE_ATTR   = 0x03
KOS_V9958_R15_STATUS2       = 0x02
KOS_V9958_R23_TEXT_BASE     = 0xFC
KOS_V9958_R25_WAIT_OFF      = 0x00
KOS_V9958_R25_WAIT_ON       = 0x04

KOS_V9958_BOOT_DELAY_COUNT  = 16

; Hardware-smoke host sync sequence (kernel/main.c kernel_host_sync_wait).
KOS_SMOKE_HOST_SYNC_FIRST   = 0xAA
KOS_SMOKE_HOST_SYNC_SECOND  = 0x55

KOS_SIO_TX_TIMEOUT      = 0xFFFF

; --- CTC control-word bits (see hardware.h) ---
KOS_CTC_CTRL_INTERRUPT_ENABLE = 0x80
KOS_CTC_CTRL_MODE_COUNTER     = 0x40
KOS_CTC_CTRL_PRESCALER_256    = 0x20
KOS_CTC_CTRL_EDGE_RISING      = 0x10
KOS_CTC_CTRL_TRIGGER_EXTERNAL = 0x08
KOS_CTC_CTRL_TIME_CONSTANT    = 0x04
KOS_CTC_CTRL_SOFT_RESET       = 0x02
KOS_CTC_CTRL_CONTROL_WORD     = 0x01

; --- CTC programming values (IM2 page mapping lives in irq.inc) ---
KOS_CTC0_VECTOR_BASE    = 0x00
KOS_CTC_RESET           = KOS_CTC_CTRL_SOFT_RESET | KOS_CTC_CTRL_CONTROL_WORD
KOS_CTC2_CONTROL_TIMER  = KOS_CTC_CTRL_INTERRUPT_ENABLE | KOS_CTC_CTRL_PRESCALER_256 | KOS_CTC_CTRL_TIME_CONSTANT | KOS_CTC_CTRL_CONTROL_WORD
KOS_CTC2_TIME_CONSTANT  = 250
KOS_CTC3_CONTROL_LOAD   = KOS_CTC2_CONTROL_TIMER | KOS_CTC_CTRL_SOFT_RESET
KOS_CTC3_REACH          = 256

; --- CTC0 interrupt test programming ---
KOS_CTC0_CONTROL_TEST   = KOS_CTC_CTRL_INTERRUPT_ENABLE | KOS_CTC_CTRL_PRESCALER_256 | KOS_CTC_CTRL_TIME_CONSTANT | KOS_CTC_CTRL_SOFT_RESET | KOS_CTC_CTRL_CONTROL_WORD
KOS_CTC0_TIME_CONSTANT  = 0x00
