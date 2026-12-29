"""python proof_check.py ELF MAP BIN: fails when a C6 PROOF image could change a C6's flash or fuses.

Flash only the BIN whose md5 it prints: it is the one made from the checked program.

It reads the finished program, not the source. Needs riscv32-esp-elf-nm on the path."""
import hashlib
import os
import re
import subprocess
import sys

BANNED = re.compile(
    r"esp_loader_flash_(start|write|finish|erase|deflate)|loader_flash_(data|end|erase|deflate)"
    r"|esp_loader_efuse|efuse_burn|burn_block|efuse_clear_pgm"
    r"|^loader_write_reg_cmd|^loader_flash_begin|spi_flash_command|_binary_")
# These two end in c6_proof.c, which refuses; the library's own must be gone.
REFUSED = {"__wrap_loader_write_reg_cmd", "__wrap_loader_flash_begin_cmd"}
NEEDED = {"esp_loader_flash_read", "esp_loader_connect", "c6_inspect"} | REFUSED


def names(elf, nm):
    out = subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout
    return {line.split()[-1] for line in out.splitlines() if line.split()}


def same_build(elf, mapfile, image):
    """Program, map and image of one build? The linker writes the first two
    together, and the image carries the program's SHA-256 (esp_app_desc_t)."""
    apart = abs(os.path.getmtime(elf) - os.path.getmtime(mapfile))
    if apart > 10:
        return f"program and map are {apart:.0f} s apart"
    data = open(image, "rb").read()
    if data[0xB0:0xD0] != hashlib.sha256(open(elf, "rb").read()).digest():
        return "the image was not made from this program"
    return None


def main(elf, mapfile, image, nm="riscv32-esp-elf-nm"):
    wrong = same_build(elf, mapfile, image)
    if wrong:
        sys.exit(f"NOT CHECKED: {wrong}")
    have = names(elf, nm)
    missing = NEEDED - have
    if missing:
        sys.exit(f"not a proof image, or no names in it: {sorted(missing)} missing")
    # The P4's own fuse and flash code is the IDF's and has other names.
    bad = sorted(n for n in have if BANNED.search(n))
    text = open(mapfile, encoding="utf-8", errors="replace").read()
    linked = text.split("Linker script and memory map", 1)[-1].split("Discarded input sections", 1)[0]
    members = sorted(set(re.findall(r"libesp-serial-flasher\.a\(([\w.-]+)\)", linked)))
    print("flasher library parts in the map:", ", ".join(members))
    print("flash words in the program:", ", ".join(sorted(n for n in have if "loader_flash" in n)))
    if bad:
        sys.exit(f"NOT SAFE: {bad}")
    print("ok: no flash write, erase or fuse call and no C6 image inside; the loader's register write and flash begin are refused")
    print("left on purpose, gone with the power: the helper into the C6's RAM, two registers of the C6's SDIO block (slave_init_link)")
    print("md5 of the checked image:", hashlib.md5(open(image, "rb").read()).hexdigest(), os.path.abspath(image))


if __name__ == "__main__":
    main(*sys.argv[1:])
