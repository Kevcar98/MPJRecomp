/* SPDX-License-Identifier: GPL-3.0-or-later
 * IPC service layer (NOTES > M7c design). The SDK's own client code (lifted) builds HIPC messages in the thread's TLS
 * and calls svcSendSyncRequest; here the message is parsed, handed to a host service object and the reply is written
 * back in place. Layout as documented on SwitchBrew (HIPC page):
 *   word 0: type (bits 0-15; TIPC: 16 + command), X count 16-19, A 20-23, B 24-27, W 28-31
 *   word 1: raw size in words 0-9, receive-list (C) mode 10-13, offset 20-30, handle descriptor present 31
 *   handle descriptor: bit 0 PID, 1-4 copy count, 5-8 move count; PID (8 bytes), copy, move handles
 *   X 8 bytes, A/B/W 12 bytes, raw data, C entries 8 bytes
 *   CMIF raw data: 16-byte aligned 'SFCI' header (version, command, token), arguments; reply 'SFCO' + result
 *   domains: 0x10 in-header (kind, object count, size, object id, token) before 'SFCI'; in-object ids after the data;
 *   reply: 0x10 out-header (object count) before 'SFCO', out-object ids after the output data
 *   TIPC (sm:): raw arguments right after the header; reply: result word, then output
 * Message types: 2 close, 4/6 request, 5/7 control (ConvertCurrentObjectToDomain, CopyFromCurrentDomain,
 * CloneCurrentObject, QueryPointerBufferSize, CloneCurrentObjectEx). Unknown services and commands stop by name. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "ipc.h"

#define R_OK 0u
#define R_INVALID_HANDLE 0xE401u
#define SFCI 0x49434653u
#define SFCO 0x4F434653u
#define MAX_DOMAIN_OBJECTS 1024

/* ---------------------------------------------------------------- objects and sessions */
IpcObject *ipc_object_new(const IpcInterface *iface, void *state) {
    IpcObject *o = calloc(1, sizeof *o);
    o->iface = iface; o->state = state; o->refs = 1;
    return o;
}
void ipc_object_release(IpcObject *o) {
    if (o && InterlockedDecrement(&o->refs) == 0) {
        if (o->iface->destroy) o->iface->destroy(o);
        free(o);
    }
}

typedef struct {
    volatile long refs;
    SRWLOCK lock;
    IpcObject *obj;                   /* non-domain session: its object */
    int domain;
    IpcObject *objects[MAX_DOMAIN_OBJECTS];   /* domain: object id = index + 1 */
} Session;

static uint32_t session_new(IpcObject *o) {
    Session *s = calloc(1, sizeof *s);
    s->refs = 1; s->obj = o;
    InitializeSRWLock(&s->lock);
    return mpj_handle_new(MPJ_H_SESSION, s);
}
void mpj_ipc_session_ref(void *p) { InterlockedIncrement(&((Session *)p)->refs); }
void mpj_ipc_session_closed(void *p) {
    Session *s = p;
    if (InterlockedDecrement(&s->refs)) return;
    ipc_object_release(s->obj);
    for (int i = 0; i < MAX_DOMAIN_OBJECTS; i++) ipc_object_release(s->objects[i]);
    free(s);
}
static uint32_t domain_add(Session *s, IpcObject *o) {
    for (int i = 0; i < MAX_DOMAIN_OBJECTS; i++)
        if (!s->objects[i]) { s->objects[i] = o; return (uint32_t)i + 1; }
    mpj_fatal(NULL, "ipc: domain full (%d objects)", MAX_DOMAIN_OBJECTS);
}

/* ---------------------------------------------------------------- services */
typedef struct { const char *name; IpcServiceOpen open; } ServiceEntry;
static ServiceEntry services[128];
static int nservices;
void ipc_register_service(const char *name, IpcServiceOpen open) {
    if (nservices < 128) services[nservices++] = (ServiceEntry){name, open};
}
static INIT_ONCE reg_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK reg_all(PINIT_ONCE o, PVOID p, PVOID *x) { (void)o; (void)p; (void)x; mpj_services_register(); return TRUE; }

/* ---------------------------------------------------------------- helpers for handlers */
void ipc_out(IpcResp *rs, const void *p, uint32_t n) {
    if (rs->size + n > sizeof rs->data) mpj_fatal(NULL, "ipc: reply data too large");
    memcpy(rs->data + rs->size, p, n);
    rs->size += n;
}
IpcBuf ipc_in_buffer(IpcReq *rq, int i) {
    IpcBuf a = i < rq->na ? rq->a[i] : (IpcBuf){0, 0};
    if (a.addr && a.size) return a;
    return i < rq->nx ? rq->x[i] : a;
}
IpcBuf ipc_out_buffer(IpcReq *rq, int i) {
    IpcBuf b = i < rq->nb ? rq->b[i] : (IpcBuf){0, 0};
    if (b.addr && b.size) return b;
    return i < rq->nc ? rq->cbuf[i] : b;
}
_Noreturn void ipc_unimplemented(IpcReq *rq) {
    mpj_fatal(rq->c, "ipc: %s command %u not implemented (raw %u bytes, A %d B %d X %d C %d, copy %d move %d)",
              rq->service, rq->cmd, rq->size, rq->na, rq->nb, rq->nx, rq->nc, rq->ncopy, rq->nmove);
}

/* ---------------------------------------------------------------- sm: */
static uint32_t sm_handle(IpcObject *o, IpcReq *rq, IpcResp *rs) {
    (void)o;
    switch (rq->cmd) {
    case 0: return R_OK;                                         /* RegisterClient (PID) */
    case 1: {                                                    /* GetServiceHandle(u64 name) -> move handle */
        char name[9] = {0};
        memcpy(name, rq->data, rq->size < 8 ? rq->size : 8);
        InitOnceExecuteOnce(&reg_once, reg_all, NULL, NULL);
        for (int i = 0; i < nservices; i++)
            if (!strcmp(services[i].name, name)) {
                IpcObject *svc = services[i].open();
                rs->objects[rs->nobjects++] = svc;
                mpj_log_to("ipc.log", "sm: GetServiceHandle(%s)", name);
                return R_OK;
            }
        mpj_fatal(rq->c, "ipc: the game asks sm for service \"%s\", which has no host implementation", name);
    }
    case 4: return R_OK;                                         /* DetachClient */
    }
    ipc_unimplemented(rq);
}
static const IpcInterface sm_iface = {"sm:", sm_handle, NULL};

uint32_t mpj_ipc_connect_port(Ctx *c, const char *name, uint32_t *out) {
    if (strcmp(name, "sm:")) mpj_fatal(c, "ipc: svcConnectToNamedPort(\"%s\"): only sm: is known", name);
    *out = session_new(ipc_object_new(&sm_iface, NULL));
    mpj_log_to("ipc.log", "ConnectToNamedPort(sm:) -> 0x%x", *out);
    return R_OK;
}

/* ---------------------------------------------------------------- parse / reply */
static uint64_t addr_x(const uint32_t *d) {       /* X: index 0-3, address 36-38 in 6-8, 32-35 in 12-15, size 16-31 */
    return d[1] | ((uint64_t)((d[0] >> 12) & 0xF) << 32) | ((uint64_t)((d[0] >> 6) & 0x7) << 36);
}
static IpcBuf map_desc(const uint32_t *d) {       /* A/B/W: size low, address low, word 2: attr 0-1, addr 36-38 in 2-4,
                                                      size 32-35 in 24-27, address 32-35 in 28-31 */
    IpcBuf b;
    b.size = d[0] | ((uint64_t)((d[2] >> 24) & 0xF) << 32);
    b.addr = d[1] | ((uint64_t)((d[2] >> 28) & 0xF) << 32) | ((uint64_t)((d[2] >> 2) & 0x7) << 36);
    return b;
}

static void write_reply(uint8_t *msg, size_t cap, int tipc, int domain, uint32_t result, IpcResp *rs, Session *s) {
    uint32_t out_ids[8];
    int nids = 0;
    /* returned objects: object ids in a domain, move handles otherwise */
    for (int i = 0; i < rs->nobjects; i++) {
        if (domain) out_ids[nids++] = domain_add(s, rs->objects[i]);
        else rs->move[rs->nmove++] = session_new(rs->objects[i]);
    }
    uint32_t *w = (uint32_t *)msg;
    memset(msg, 0, 16);
    int has_special = rs->ncopy || rs->nmove;
    size_t off = 8;
    if (has_special) {
        w[2] = (uint32_t)(rs->ncopy << 1) | (uint32_t)(rs->nmove << 5);
        off = 12;
        for (int i = 0; i < rs->ncopy; i++, off += 4) memcpy(msg + off, &rs->copy[i], 4);
        for (int i = 0; i < rs->nmove; i++, off += 4) memcpy(msg + off, &rs->move[i], 4);
    }
    size_t raw_start = off, payload;
    if (tipc) {
        memcpy(msg + off, &result, 4);
        memcpy(msg + off + 4, rs->data, rs->size);
        payload = 4 + rs->size;
    } else {
        size_t p = ((uintptr_t)msg + off + 15 & ~(uintptr_t)15) - (uintptr_t)msg, aligned = p;
        memset(msg + off, 0, p - off);
        if (domain) {
            uint32_t dh[4] = {(uint32_t)nids, 0, 0, 0};
            memcpy(msg + p, dh, 16);
            p += 16;
        }
        uint32_t hdr[4] = {SFCO, 0, result, 0};
        memcpy(msg + p, hdr, 16);
        memcpy(msg + p + 16, rs->data, rs->size);
        p += 16 + rs->size;
        if (domain) { memcpy(msg + p, out_ids, 4u * nids); p += 4u * nids; }
        payload = (p - aligned) + 16;                  /* the 0x10 bytes of alignment padding are always counted */
    }
    uint32_t words = (uint32_t)((payload + 3) / 4);
    if (raw_start + words * 4 > cap) mpj_fatal(NULL, "ipc: reply larger than the message buffer");
    w[0] = 0;
    w[1] = words | (has_special ? 0x80000000u : 0);
}

uint32_t mpj_ipc_request(Ctx *c, uint32_t handle, uint8_t *msg, size_t cap) {
    Session *s = mpj_handle_get(handle, MPJ_H_SESSION);
    if (!s) return R_INVALID_HANDLE;
    const uint32_t *w = (const uint32_t *)msg;
    IpcReq rq;
    memset(&rq, 0, sizeof rq);
    rq.c = c;
    uint32_t type = w[0] & 0xFFFF;
    int nx = (w[0] >> 16) & 0xF, na = (w[0] >> 20) & 0xF, nb = (w[0] >> 24) & 0xF, nw = (w[0] >> 28) & 0xF;
    uint32_t raw_words = w[1] & 0x3FF, cmode = (w[1] >> 10) & 0xF;
    size_t off = 8;
    if (w[1] & 0x80000000u) {
        uint32_t sp = w[2];
        off = 12;
        if (sp & 1) { rq.has_pid = 1; memcpy(&rq.pid, msg + off, 8); off += 8; }
        rq.ncopy = (sp >> 1) & 0xF; rq.nmove = (sp >> 5) & 0xF;
        for (int i = 0; i < rq.ncopy; i++, off += 4) memcpy(&rq.copy[i], msg + off, 4);
        for (int i = 0; i < rq.nmove; i++, off += 4) memcpy(&rq.move[i], msg + off, 4);
    }
    for (int i = 0; i < nx; i++, off += 8) {
        const uint32_t *d = (const uint32_t *)(msg + off);
        rq.x[i].addr = addr_x(d); rq.x[i].size = d[0] >> 16;
    }
    rq.nx = nx;
    for (int i = 0; i < na; i++, off += 12) rq.a[i] = map_desc((const uint32_t *)(msg + off));
    for (int i = 0; i < nb; i++, off += 12) rq.b[i] = map_desc((const uint32_t *)(msg + off));
    for (int i = 0; i < nw; i++, off += 12) rq.w[i] = map_desc((const uint32_t *)(msg + off));
    rq.na = na; rq.nb = nb; rq.nw = nw;
    size_t raw = off;
    if (cmode >= 2) {                                   /* C entries after the raw data (or at the given offset) */
        size_t coff = ((w[1] >> 20) & 0x7FF) ? ((w[1] >> 20) & 0x7FF) * 4 : raw + raw_words * 4;
        int n = cmode == 2 ? 1 : (int)cmode - 2;
        for (int i = 0; i < n && i < 16; i++, coff += 8) {
            const uint32_t *d = (const uint32_t *)(msg + coff);
            rq.cbuf[i].addr = d[0] | ((uint64_t)(d[1] & 0x7F) << 32);
            rq.cbuf[i].size = d[1] >> 16;
        }
        rq.nc = n;
    }

    IpcResp rs;
    memset(&rs, 0, sizeof rs);
    uint32_t result;
    int tipc = type >= 16;
    IpcObject *target = s->obj;

    if (type == 2) {                                    /* Close: the client closes its handle next */
        return R_OK;
    } else if (tipc) {
        rq.tipc = 1;
        rq.cmd = type - 16;
        rq.data = msg + raw; rq.size = raw_words * 4;
        rq.service = target->iface->name;
        result = target->iface->handle(target, &rq, &rs);
    } else if (type == 5 || type == 7) {                /* control */
        size_t p = ((uintptr_t)msg + raw + 15 & ~(uintptr_t)15) - (uintptr_t)msg;
        const uint32_t *h = (const uint32_t *)(msg + p);
        if (h[0] != SFCI) mpj_fatal(c, "ipc: control message without SFCI header");
        rq.cmd = h[2];
        rq.data = msg + p + 16;
        result = R_OK;
        AcquireSRWLockExclusive(&s->lock);
        switch (rq.cmd) {
        case 0:                                         /* ConvertCurrentObjectToDomain -> object id */
            if (!s->domain) { s->domain = 1; s->objects[0] = s->obj; s->obj = NULL; InterlockedIncrement(&s->objects[0]->refs); }
            IPC_OUT32(&rs, 1);
            break;
        case 1: {                                       /* CopyFromCurrentDomain(object id) -> move handle */
            uint32_t id = *(const uint32_t *)rq.data;
            IpcObject *o = s->domain && id && id <= MAX_DOMAIN_OBJECTS ? s->objects[id - 1] : NULL;
            if (!o) { result = 0x1A60A; break; }      /* sf: object not found (UNVERIFIED code) */
            InterlockedIncrement(&o->refs);
            rs.move[rs.nmove++] = session_new(o);
            break;
        }
        case 2: case 4: {                               /* CloneCurrentObject(Ex) -> move handle to the same session */
            InterlockedIncrement(&s->refs);
            rs.move[rs.nmove++] = mpj_handle_new(MPJ_H_SESSION, s);
            break;
        }
        case 3: { uint16_t sz = 0x8000; ipc_out(&rs, &sz, 2); break; }   /* QueryPointerBufferSize */
        default:
            ReleaseSRWLockExclusive(&s->lock);
            mpj_fatal(c, "ipc: control command %u not implemented", rq.cmd);
        }
        ReleaseSRWLockExclusive(&s->lock);
        write_reply(msg, cap, 0, 0, result, &rs, s);
        return R_OK;
    } else if (type == 4 || type == 6) {                /* request */
        size_t p = ((uintptr_t)msg + raw + 15 & ~(uintptr_t)15) - (uintptr_t)msg;
        const uint8_t *body = msg + p;
        uint32_t datasize = raw_words * 4 - (uint32_t)(p - raw) - 16;
        if (s->domain) {
            uint8_t kind = body[0], nobj = body[1];
            uint16_t dsize;
            uint32_t id;
            memcpy(&dsize, body + 2, 2); memcpy(&id, body + 4, 4);
            IpcObject *o = id && id <= MAX_DOMAIN_OBJECTS ? s->objects[id - 1] : NULL;
            if (kind == 2) {                            /* close this domain object */
                if (o) { s->objects[id - 1] = NULL; ipc_object_release(o); }
                write_reply(msg, cap, 0, 1, R_OK, &rs, s);
                return R_OK;
            }
            if (!o) mpj_fatal(c, "ipc: domain object %u does not exist", id);
            target = o;
            for (int i = 0; i < nobj && i < 8; i++) memcpy(&rq.in_objects[i], body + 16 + dsize + 4 * i, 4);
            rq.nin_objects = nobj;
            body += 16;
            datasize = dsize >= 16 ? dsize - 16u : 0;
        }
        const uint32_t *h = (const uint32_t *)body;
        if (h[0] != SFCI) mpj_fatal(c, "ipc: request without SFCI header (type %u, %s)", type, target->iface->name);
        rq.cmd = h[2];
        rq.data = body + 16;
        rq.size = datasize;
        rq.service = target->iface->name;
        result = target->iface->handle(target, &rq, &rs);
    } else {
        mpj_fatal(c, "ipc: message type %u not supported", type);
    }
    static volatile long seen;
    if (InterlockedIncrement(&seen) <= 200)
        mpj_log_to("ipc.log", "%s cmd %u -> 0x%x", rq.service, rq.cmd, result);
    write_reply(msg, cap, tipc, s->domain && !tipc, result, &rs, s);
    return R_OK;
}
