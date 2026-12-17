/* Save/restore the plain-data part of Musashi's CPU context. Everything before the
 * first pointer member (cycle tables, callbacks) is position independent. */
#include <stddef.h>
#include <string.h>
#include "cpu/m68kcpu.h"
#define CPU_PREFIX offsetof(m68ki_cpu_core, cyc_instruction)
size_t cpu_state_size(void) { return CPU_PREFIX; }
void cpu_state_save(void *buf) { memcpy(buf, &m68ki_cpu, CPU_PREFIX); }
void cpu_state_load(const void *buf) { memcpy(&m68ki_cpu, buf, CPU_PREFIX); }
