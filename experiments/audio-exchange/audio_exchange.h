// Blood functions for the real-time thread, see exchange.blood, and the counter of allocations.c.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void audio_exchange_began(uint64_t handle, uint32_t clock, uint32_t rate, uint64_t position, uint64_t duration,
	uint64_t xrun, uint64_t now_ns);
int32_t audio_exchange_render(uint64_t handle, float *out, size_t samples);
void audio_exchange_ended(uint64_t handle, uint64_t position, uint64_t now_ns, bool allocated);

// What the calling thread allocated, freed, mapped and unmapped so far.
uint64_t audio_exchange_allocations(void);
