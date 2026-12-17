CC ?= gcc
CFLAGS ?= -O2 -Wall -Wno-unused-function
CPU = cpu/m68kcpu.c cpu/m68kops.c cpu/m68kdasm.c cpu/softfloat/softfloat.c
tbhl: st.c cpu_state.c main_headless.c $(CPU) rom_bin.h rom_syms.h st.h p4_bin.h p4_syms.h
	$(CC) $(CFLAGS) -Icpu -o $@ st.c cpu_state.c main_headless.c $(CPU) -lm
