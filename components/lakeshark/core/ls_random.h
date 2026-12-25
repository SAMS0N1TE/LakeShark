/* Random numbers for keys, on a chip without a radio of its own.

   The P4's generator is only sure to be random while noise is fed into it. In
   the chips with Wi-Fi the radio does that; here it is the voltage converter,
   and IDF's bootloader switches that off before the app starts. What is left,
   clock mismatch and the 8 MHz oscillator, passed Espressif's tests, but they
   do not promise more.

   So the start of app_main switches the converter's noise on once, reads 64
   bytes, and switches it off again before anything measures a voltage. From
   then on every esp_random and esp_fill_random in the firmware (the linker
   sends them here: keys, TLS, passwords, apps) gives the generator's word
   XORed with a ChaCha20 stream keyed by those bytes. Nobody has to ask for it,
   and it is never weaker than the generator alone. */
#ifndef LS_RANDOM_H
#define LS_RANDOM_H
#ifdef __cplusplus
extern "C" {
#endif
void ls_random_boot(void);      /* once, from app_main, 15 ms */
#ifdef __cplusplus
}
#endif
#endif
