#ifndef PGFUZZ_STUB_LIBAIO_H
#define PGFUZZ_STUB_LIBAIO_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
typedef void *io_context_t;
struct iocb {
    void *data;
    unsigned key;
    short aio_lio_opcode;
    short aio_reqprio;
    unsigned aio_fildes;
    union { uint64_t aio_nbytes; } u1;
    union { uint64_t aio_offset; } u2;
    union { void *aio_buf; } u3;
    union { uint64_t aio_nbytes; } u4;
    union { uint64_t aio_offset; } u5;
};
struct io_event { void *data; struct iocb *obj; long res; long res2; };
struct iocb *io_prep_pread(struct iocb *iocb, int fd, void *buf, size_t count, long long offset);
struct iocb *io_prep_pwrite(struct iocb *iocb, int fd, void *buf, size_t count, long long offset);
int io_setup(unsigned nr_events, void **ctxp);
int io_destroy(void *ctx);
int io_submit(void *ctx, long nr, struct iocb **iocbpp);
int io_getevents(void *ctx, long min_nr, long nr, struct io_event *events, const struct timespec *timeout);
int io_cancel(void *ctx, struct iocb *iocb, struct io_event *result);
#endif