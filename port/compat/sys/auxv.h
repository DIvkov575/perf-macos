#pragma once
#define AT_HWCAP 16
#define AT_HWCAP2 26
static inline unsigned long getauxval(unsigned long t) { (void)t; return 0; }
