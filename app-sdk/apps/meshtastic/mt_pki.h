/* Public-key direct messages (Meshtastic 2.5+): X25519 between the two nodes,
   SHA-256 of the shared secret as an AES-256 key, AES-CCM with an 8-byte tag.
   The 13-byte nonce is the packet id (4 bytes LE), a 4-byte extra nonce the
   sender picks, the sender's node number (4 bytes LE) and a zero byte; the
   frame carries ciphertext, tag, extra nonce. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MT_PKI_OVERHEAD 12      /* 8-byte tag + 4-byte extra nonce */

/* RFC 7748 X25519: out = scalar * point (point NULL = the base point 9). */
void mt_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *point);
/* The AES key two nodes share: SHA-256(X25519(my_private, their_public)). */
void mt_pki_shared(const uint8_t my_private[32], const uint8_t their_public[32], uint8_t key[32]);

/* Frame helpers: plain (n bytes) -> out (n + 12 bytes), and back (n includes
   the 12). Decrypt returns the plain length, -1 when the tag does not match. */
int mt_pki_seal(const uint8_t key[32], uint32_t from, uint32_t id, uint32_t extra,
                const uint8_t *plain, size_t n, uint8_t *out);
int mt_pki_open(const uint8_t key[32], uint32_t from, uint32_t id,
                const uint8_t *frame, size_t n, uint8_t *out);
