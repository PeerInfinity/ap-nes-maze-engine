/* ap-nes-maze-engine: MMC3, 32 KiB PRG laid out as fixed holes (layout.json).
 *   PRG bank 0  $8000-$9FFF  data slot (APMZ v1 bytes, written by the converter; empty here)
 *   PRG bank 1  $A000-$BFFF  code too (0.8.0, S8): functions marked BANK1 (section .prg_bank1). R7 = 1 is set once at
 *                            boot (mmc3_init, before any of them runs) and never changed, so it is as fixed as $C000
 *   PRG bank 2  $C000-$C03F  AP header slot (64 bytes, zero here; spec 2)
 *               $C040-$DFFF  } code + rodata (the fixed 16 KiB: never banked in PRG mode 0)
 *   PRG bank 3  $E000-$FFFF  }
 * No CHR-ROM (0.3.0): 8 KiB of CHR-RAM, which the engine fills at boot from the data's CHR block.
 * FULL() pads every region, so the holes sit at fixed file offsets: file = 16 + prg_offset.
 * Based on the SDK's nes-mmc3 prg-rom-fixed.ld, with the single prg_rom region split. */
INCLUDE layout.ld
INCLUDE common.ld
INCLUDE c-in-ram.ld

INPUT(reset-fixed.o)

MEMORY {
  data_slot_rom   : ORIGIN = 0x8000, LENGTH = 0x2000
  prg_bank1       : ORIGIN = 0xA000, LENGTH = 0x2000
  prg_bank2       : ORIGIN = 0x2A000, LENGTH = 0x2000
  prg_bank3       : ORIGIN = 0x3A000, LENGTH = 0x2000
  prg_bank4       : ORIGIN = 0x4A000, LENGTH = 0x2000
  prg_bank5       : ORIGIN = 0x5A000, LENGTH = 0x2000
  header_slot_rom : ORIGIN = 0xC000, LENGTH = 0x40
  prg_rom_fixed   : ORIGIN = 0xC040, LENGTH = 0x3FC0
}
REGION_ALIAS("c_readonly", prg_rom_fixed)

SECTIONS {
  .data_slot_fill   : { BYTE(0) } >data_slot_rom
  .header_slot_fill : { BYTE(0) } >header_slot_rom
  .prg_rom_fixed : { *(.prg_rom_fixed .prg_rom_fixed.*) } >prg_rom_fixed
  .prg_bank1 : { *(.prg_bank1 .prg_bank1.*) } >prg_bank1
  .prg_bank2 : { *(.prg_bank2 .prg_bank2.*) } >prg_bank2
  .prg_bank3 : { *(.prg_bank3 .prg_bank3.*) } >prg_bank3
}
INCLUDE dpcm.ld
INCLUDE _reset.ld

OUTPUT_FORMAT {
  INCLUDE ines-header.ld
  FULL(data_slot_rom)
  FULL(prg_bank1)
  FULL(prg_bank2)
  FULL(prg_bank3)
  FULL(prg_bank4)
  FULL(prg_bank5)
  FULL(header_slot_rom)
  FULL(prg_rom_fixed)
}
