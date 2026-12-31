// Counts what each thread asks the C library or the kernel for in memory. Blood's own counter
// leaves out arenas and everything outside Blood. These definitions take the place of those in
// libc for the whole program, PipeWire's library included. They need glibc.
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "audio_exchange.h"

static _Thread_local uint64_t allocations;

uint64_t audio_exchange_allocations(void) { return allocations; }

void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void *__libc_realloc(void *, size_t);
void *__libc_memalign(size_t, size_t);
void __libc_free(void *);

void *malloc(size_t n) { allocations++; return __libc_malloc(n); }
void *calloc(size_t n, size_t size) { allocations++; return __libc_calloc(n, size); }
void *realloc(void *p, size_t n) { allocations++; return __libc_realloc(p, n); }
void *memalign(size_t align, size_t n) { allocations++; return __libc_memalign(align, n); }
void *aligned_alloc(size_t align, size_t n) { return memalign(align, n); }
int posix_memalign(void **out, size_t align, size_t n)
{
	if (align < sizeof(void *) || (align & (align - 1)) != 0) return EINVAL;
	int saved = errno;
	void *p = memalign(align, n);
	errno = saved;
	if (p == NULL) return ENOMEM;
	*out = p;
	return 0;
}
void free(void *p)
{
	if (p != NULL) allocations++;
	__libc_free(p);
}
void *mmap(void *at, size_t n, int prot, int flags, int fd, off_t offset)
{
	allocations++;
	return (void *)syscall(SYS_mmap, at, n, prot, flags, fd, offset);
}
void *mmap64(void *at, size_t n, int prot, int flags, int fd, off64_t offset)
{
	return mmap(at, n, prot, flags, fd, offset);
}
int munmap(void *at, size_t n)
{
	allocations++;
	return (int)syscall(SYS_munmap, at, n);
}

struct probe {
	uint64_t handle, blocks, allocations;
	int32_t provoke;
};

static void *probe_main(void *data)
{
	struct probe *probe = data;
	float out[256];
	for (uint64_t i = 0; i < probe->blocks; i++) {
		uint64_t before = allocations;
		audio_exchange_began(probe->handle, 1, 48000, i * 128, 128, 0, i * 2666667);
		audio_exchange_render(probe->handle, out, 256);
		audio_exchange_ended(probe->handle, i * 128, i * 2666667 + 1000, false);
		if (probe->provoke == 1) {
			void *volatile p = malloc(16);
			free(p);
		}
		if (probe->provoke == 2) {
			void *p = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			munmap(p, 4096);
		}
		probe->allocations += allocations - before;
	}
	return NULL;
}

uint64_t audio_exchange_probe(uint64_t handle, uint64_t blocks, int32_t provoke)
{
	struct probe probe = { .handle = handle, .blocks = blocks, .provoke = provoke };
	pthread_t thread;
	if (pthread_create(&thread, NULL, probe_main, &probe) != 0) return UINT64_MAX;
	pthread_join(thread, NULL);
	return probe.allocations;
}
