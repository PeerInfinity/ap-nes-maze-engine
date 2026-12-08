# ap-nes-maze-engine. LLVM_MOS = the llvm-mos SDK root (holds bin/mos-nes-mmc3-clang).
LLVM_MOS ?= $(HOME)/CC/tools/llvm-mos/llvm-mos
CC := $(LLVM_MOS)/bin/mos-nes-mmc3-clang
NM := $(LLVM_MOS)/bin/llvm-nm
CFLAGS := -Os -Wall -Wextra -Werror -std=c11 -Ibuild
B := build

all: $(B)/engine.nes $(B)/engine.layout.json

$(B)/layout.h $(B)/layout.ld: layout.json tools/gen-layout.mjs
	node tools/gen-layout.mjs $(B)

$(B)/chr.c: tools/gen-chr.mjs
	node tools/gen-chr.mjs $@

$(B)/engine.nes: src/engine.c $(B)/chr.c $(B)/layout.h $(B)/layout.ld link/engine.ld
	$(CC) $(CFLAGS) -L$(B) -Tlink/engine.ld src/engine.c $(B)/chr.c -lneslib -o $@

$(B)/engine.layout.json: $(B)/engine.nes tools/emit-layout.mjs layout.json
	node tools/emit-layout.mjs layout.json $(B)/engine.nes $(B)/engine.nes.elf $(NM) $@

clean:
	rm -rf $(B)

.PHONY: all clean
