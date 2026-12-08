
#ifndef P25P1_CHECK_NID_H_3af071e917ea43fdb51326e2cbfbde0a
#define P25P1_CHECK_NID_H_3af071e917ea43fdb51326e2cbfbde0a

#ifdef __cplusplus
extern "C" {
#endif

int check_NID(char* bch_code, int* new_nac, char* new_duid, unsigned char parity);

int check_NID_ec(char* bch_code, int* new_nac, char* new_duid, unsigned char parity,
                 int* errors_out);

/* How many of the 63 received BCH bits differ from the NID codeword for this
 * NAC and DUID (0 to 15). */
int nid_distance(const char* bch_code, int nac, int duid);

/* The 63-bit BCH codeword of a NID, in the order dsd_frame.c gathers it. */
void p25_nid_encode(int nac, int duid, char cw[63]);

#ifdef __cplusplus
}
#endif

#endif
