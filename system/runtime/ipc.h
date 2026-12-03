/* SPDX-License-Identifier: GPL-3.0-or-later
 * IPC service layer (NOTES > M7c design): host service objects behind kernel session handles. */
#ifndef MPJ_IPC_H
#define MPJ_IPC_H
#include "mpjrt.h"

typedef struct { uint64_t addr, size; } IpcBuf;

typedef struct {
    Ctx *c;
    const char *service;            /* interface name, for reports */
    int tipc;
    uint32_t cmd;
    const uint8_t *data;            /* raw arguments after the CMIF header (or the TIPC raw data) */
    uint32_t size;
    int has_pid; uint64_t pid;
    uint32_t copy[8], move[8]; int ncopy, nmove;
    IpcBuf x[16], a[16], b[16], w[16], cbuf[16]; int nx, na, nb, nw, nc;
    uint32_t in_objects[8]; int nin_objects;
} IpcReq;

typedef struct IpcObject IpcObject;
typedef struct {
    uint8_t data[0x200]; uint32_t size;            /* raw output after the result */
    uint32_t copy[8], move[8]; int ncopy, nmove;
    IpcObject *objects[8]; int nobjects;           /* returned interfaces: move handles, or object ids in a domain */
} IpcResp;

typedef uint32_t (*IpcHandler)(IpcObject *o, IpcReq *rq, IpcResp *rs);
typedef struct { const char *name; IpcHandler handle; void (*destroy)(IpcObject *o); } IpcInterface;
struct IpcObject { const IpcInterface *iface; void *state; volatile long refs; };

IpcObject *ipc_object_new(const IpcInterface *iface, void *state);
void ipc_object_release(IpcObject *o);

/* helpers for service handlers */
#define IPC_IN(rq, type, off) (*(const type *)((rq)->data + (off)))
void ipc_out(IpcResp *rs, const void *p, uint32_t n);
#define IPC_OUT32(rs, v) do { uint32_t v_ = (uint32_t)(v); ipc_out((rs), &v_, 4); } while (0)
#define IPC_OUT64(rs, v) do { uint64_t v_ = (uint64_t)(v); ipc_out((rs), &v_, 8); } while (0)
IpcBuf ipc_in_buffer(IpcReq *rq, int i);       /* i-th input buffer: A, or X when the A of an auto-select pair is empty */
IpcBuf ipc_out_buffer(IpcReq *rq, int i);      /* i-th output buffer: B, or C when the B is empty */
_Noreturn void ipc_unimplemented(IpcReq *rq);

/* services: name -> root object factory (sm:GetServiceHandle) */
typedef IpcObject *(*IpcServiceOpen)(void);
void ipc_register_service(const char *name, IpcServiceOpen open);
void mpj_services_register(void);              /* every service file's registration (ipc.c calls it once) */

#endif
