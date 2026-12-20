# libopus (prebuilt decoder)

`libopus_dec.a` is libopus 1.5.2 built for the ESP32-P4 from the release tarball
https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
(sha256 65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1, as published in
https://downloads.xiph.org/releases/opus/SHA256SUMS.txt). `opus.h`, `opus_defines.h` and
`opus_types.h` are copied unchanged from its `include/`. Licence: BSD-3-Clause, see `LICENSE`.

LAKE TV uses it to play the soundtrack a PC studio channel carries inside its pictures
(board/tv_music.inc). Only the decoder entry points are linked; the TV module carries it as a
relocatable image like tinyh264 (components/apps/modules/modules.json).

Built with the IDF 5.5 toolchain (riscv32-esp-elf-gcc 14.2.0_20260121): every file listed in
`celt_sources.mk` (CELT_SOURCES), `silk_sources.mk` (SILK_SOURCES, SILK_SOURCES_FIXED) and
`opus_sources.mk` (OPUS_SOURCES), each compiled with

    -march=rv32imafc_zicsr_zifencei -mabi=ilp32f -O2 -ffunction-sections -fdata-sections
    -msmall-data-limit=0 -fno-common -DOPUS_BUILD -DFIXED_POINT=1 -DDISABLE_FLOAT_API
    -DNONTHREADSAFE_PSEUDOSTACK -DGLOBAL_STACK_SIZE=65536 -DHAVE_LRINT -DHAVE_LRINTF
    -Iinclude -Icelt -Isilk -Isilk/fixed -I.

and archived with `riscv32-esp-elf-ar rcs`. The scratch stack is one 64 KB heap block, so only
one task may decode at a time.

- `libopus_dec.a` sha256: ea98905b240397945d7b4e1dbb2af0301c6a726f735b46796bf70192b4bf7792
