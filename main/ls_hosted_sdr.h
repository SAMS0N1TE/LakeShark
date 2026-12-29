/* Joins the receiver driver (components/lakeshark/radio/c6_sdr.h) to this
   board's coprocessor. See ls_hosted_sdr.c. */
#ifndef LS_HOSTED_SDR_H
#define LS_HOSTED_SDR_H
/* Once, after the link to the coprocessor is up. Starts no run. */
void ls_hosted_sdr_start(void);
/* `c6 sdr`: who answers and its memory. `c6 sdr keep`: this image is good. */
void ls_hosted_sdr_console(int argc, char **argv);
#endif
