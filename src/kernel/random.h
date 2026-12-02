#ifndef RANDOM_H
#define RANDOM_H

/* Kernel cryptographic random number generator (ChaCha20 based). */
void random_init(void);
void random_get_bytes(void* buffer, unsigned int length);
void random_add_entropy(const void* data, unsigned int length);
/* Cheap: mixes the cycle counter and an event tag (safe in interrupts). */
void random_add_timing(unsigned int event);
/* 0 = none, 1 = RDRAND, 2 = RDSEED and RDRAND */
int random_hardware_source(void);

#endif
