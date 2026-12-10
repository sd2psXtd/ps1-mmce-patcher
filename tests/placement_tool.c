/* Conditional boot placement for one PS-X EXE, using the guest allocator.
 * Assumes a mounted disc with an accessible raw data-track file, no modules,
 * and no reclaimable kernel ranges. It does not prove runtime safety. */
#include "../libcd_layout.h"
#include "../resident_place.h"
#include "../crt0.h"
#include "../idle_detect.h"
#include "../launcher/core.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "payload_blob.h"

static struct pv2_libcd_workspace dws;
static struct pv2_layout_workspace lws;
static struct pv2_layout_result lay;

static void notice(void *ctx, enum pv2_resident_notice event) {
    *(unsigned *)ctx |= 1u << event;
}


enum capture_field {
    WINDOW_START, WINDOW_END, MODE, FLAGS, SCRATCH_BYTES, VARIANT, MODULES,
    KERNEL_COUNT, INPUT_END, PLACE_RESULT, PLACE_FLAGS, NEEDED_BYTES, SCRATCH_AT,
    PLACE_END, KERNEL_START, KERNEL_END, CHUNK, CHUNK_AT, EXE_SHA_WORD
};

/* Parse only allocator records; unrelated guest diagnostics are permitted. */
struct capture {
    uint32_t value[PLACE_END + 1], seen;
    struct pv2_range kernel[PV2_RESIDENT_RANGE_CAP];
    uint32_t nk, chunks[PV2_MAX_CHUNKS], chunk_at[PV2_MAX_CHUNKS], nc;
    uint32_t sha_words, sha[8];
};
static int replay(const char *path, struct pv2_resident_request *req,
                  const uint8_t *exe, size_t size, uint8_t *needed, uint32_t *addr) {
    const struct pv2_payload *p = req->payload;
    static char buf[1u << 20];
    static struct capture c;
    const char *keys[] = {"WINDOW START", "WINDOW END", "MODE", "FLAGS", "SCRATCH BYTES",
                          "VARIANT", "MODULES", "KERNEL COUNT", "INPUT END", "PLACE RESULT", "PLACE FLAGS",
                          "NEEDED BYTES", "SCRATCH AT", "PLACE END", "KERNEL START",
                          "KERNEL END", "CHUNK", "CHUNK AT", "EXE SHA WORD"};
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    int bad = ferror(f) || !feof(f); fclose(f);
    if (bad) { fprintf(stderr, "capture too large or unreadable\n"); return 2; }
    /* Some serial captures contain literal backslash-r/backslash-n. */
    size_t j = 0;
    for (size_t i = 0; i < n; ++i) {
        if (buf[i] == '\\' && i + 1 < n && (buf[i+1] == 'r' || buf[i+1] == 'n')) {
            buf[j++] = buf[++i] == 'r' ? '\r' : '\n';
        } else buf[j++] = buf[i];
    }
    buf[j] = 0;
    int phase = 0, pending = 0;
    for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        while (isspace((unsigned char)*line)) ++line;
        if (!strncmp(line, "[ps1]", 5)) { line += 5; while (isspace((unsigned char)*line)) ++line; }
        if (strncmp(line, "PV2 ", 4)) { if (pending) goto malformed; continue; }
        line += 4;
        int k = -1;
        /* Longer keys first to distinguish CHUNK from CHUNK AT. */
        for (int i = EXE_SHA_WORD; i >= 0; --i) {
            size_t z = strlen(keys[i]);
            if (!strncmp(line, keys[i], z) && isspace((unsigned char)line[z])) { k = i; line += z; break; }
        }
        if (k < 0) { if (pending) goto malformed; continue; }
        while (isspace((unsigned char)*line)) ++line;
        char *end; unsigned long v = strtoul(line, &end, 16);
        while (isspace((unsigned char)*end)) ++end;
        if (end == line || *end || v > 0xfffffffful || (pending && k != pending)) goto malformed;
        if (k <= PLACE_END) {
            if ((c.seen & (1u << k)) || (k <= INPUT_END ? phase != 0 : phase != 1)) goto malformed;
            c.seen |= 1u << k; c.value[k] = (uint32_t)v;
            if (k == INPUT_END || k == PLACE_END) {
                if (v || c.seen != (1u << (k + 1)) - 1u) goto malformed;
                ++phase;
            }
        } else if (k == KERNEL_START) {
            if (phase || c.nk >= PV2_RESIDENT_RANGE_CAP) goto malformed;
            c.kernel[c.nk].start = (uint32_t)v; pending = KERNEL_END;
        } else if (k == KERNEL_END) {
            if (phase || pending != KERNEL_END || v <= c.kernel[c.nk].start) goto malformed;
            c.kernel[c.nk++].end = (uint32_t)v; pending = 0;
        } else if (k == CHUNK) {
            if (phase != 1 || c.nc >= PV2_MAX_CHUNKS || v >= p->chunk_count) goto malformed;
            for (uint32_t i = 0; i < c.nc; ++i) if (c.chunks[i] == v) goto malformed;
            c.chunks[c.nc] = (uint32_t)v; pending = CHUNK_AT;
        } else if (k == CHUNK_AT) {
            if (phase != 1 || pending != CHUNK_AT) goto malformed;
            c.chunk_at[c.nc++] = (uint32_t)v; pending = 0;
        } else {
            if (phase || c.sha_words == 8) goto malformed;
            c.sha[c.sha_words++] = (uint32_t)v;
        }
    }
    if (phase != 2 || pending || c.sha_words != 8 || c.nk != c.value[KERNEL_COUNT] ||
        c.value[VARIANT] != (uint32_t)(p - pv2_payloads) || c.value[MODULES] ||
        (c.value[FLAGS] & ~5u) || (c.value[MODE] & ~(PV2_NEED_DISC | PV2_NEED_STREAM))) goto malformed;
    struct sha256 sha;
    uint8_t digest[32];
    sha_init(&sha);
    sha_update(&sha, exe, size);
    sha_final(&sha, digest);
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t *word = digest + 4 * i;
        uint32_t value = (uint32_t)word[0] << 24 | (uint32_t)word[1] << 16 | (uint32_t)word[2] << 8 | word[3];
        if (value == c.sha[i]) continue;
        fprintf(stderr, "EXE SHA-256 differs from allocator capture\n");
        return 2;
    }
    req->window = (struct pv2_range){c.value[WINDOW_START], c.value[WINDOW_END]};
    req->mode = (int)c.value[MODE]; req->use_idle = !!(c.value[FLAGS] & 1);
    req->load_exec = 0; req->allow_window = !!(c.value[FLAGS] & 4);
    req->scratch_bytes = c.value[SCRATCH_BYTES]; req->kernel = c.kernel; req->kernel_count = c.nk;
    struct pv2_resident_result result = {0};
    int rc = pv2_resident_place(req, needed, addr, &result);
    uint32_t flags = !!result.in_libcd | (!!result.use_idle << 1) | (!!result.load_exec << 2);
    if ((uint32_t)rc != c.value[PLACE_RESULT] || flags != c.value[PLACE_FLAGS] || result.need_bytes != c.value[NEEDED_BYTES] ||
        result.scratch != c.value[SCRATCH_AT] || (rc && c.nc)) goto mismatch;
    if (!rc) {
        uint32_t count = 0;
        for (uint32_t i = 0; i < p->chunk_count; ++i) if (needed[i]) ++count;
        if (count != c.nc) goto mismatch;
        for (uint32_t i = 0; i < c.nc; ++i)
            if (!needed[c.chunks[i]] || addr[c.chunks[i]] != c.chunk_at[i]) goto mismatch;
    }
    printf("allocator replay matched (%u chunks)\n", c.nc); return 0;
malformed:
    fprintf(stderr, "invalid, incomplete, or unsupported allocator capture\n"); return 2;
mismatch:
    fprintf(stderr, "allocator replay differs: result=%d flags=%08x needed=%08x scratch=%08x\n",
            rc, flags, result.need_bytes, result.scratch); return 1;
}


int main(int argc, char **argv) {
    static uint8_t file[4u << 20], needed[PV2_MAX_CHUNKS];
    static uint32_t addr[PV2_MAX_CHUNKS];
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    FILE *f; size_t len; uint32_t load; struct exe_header h;
    if ((argc != 2 && argc != 3) || !(f = fopen(argv[1], "rb"))) return 2;
    len = fread(file, 1, sizeof file, f);
    int truncated = !feof(f); fclose(f);
    if (len < 2048 || truncated || memcmp(file, "PS-X EXE", 8)) {
        printf("{\"mode\":-1,\"conditional\":true,\"reason\":\"invalid or oversized EXE\"}\n"); return argc == 3 ? 2 : 0;
    }
    if (pv2_boot_header_parse(file, (uint32_t)len, &h, &load)) {
        printf("{\"mode\":-1,\"conditional\":true,\"reason\":\"invalid boot header\"}\n"); return argc == 3 ? 2 : 0;
    }
    pv2_image im = {file + 2048, h.size, h.base};
    struct pv2_libcd_result det;
    const struct pv2_payload *full = &pv2_payloads[PV2_PAYLOAD_VARIANTS - 1], *p = 0;
    for (uint32_t i = 0; i < full->hook_count; ++i) hooked[full->hooks[i].name] = 1;
    pv2_libcd_detect(&im, &dws, &det);
    if (det.status != PV2_LIBCD_OK) { printf("{\"mode\":0,\"conditional\":true,\"reason\":\"detection failed\"}\n"); return argc == 3 ? 2 : 0; }
    pv2_libcd_layout_kuseg((int)h.kuseg);
    pv2_libcd_layout(&im, &dws, &det, hooked, &lws, &lay);
    if (lay.status || !lay.call_count) { printf("{\"mode\":0,\"conditional\":true,\"reason\":\"layout refused or no calls\"}\n"); return argc == 3 ? 2 : 0; }
    struct pv2_resident_hooks hooks;
    p = pv2_resident_hooks(pv2_payloads, PV2_PAYLOAD_VARIANTS, &lay, &det, &hooks);
    if (!p) { printf("{\"mode\":0,\"conditional\":true,\"reason\":\"hook table inconsistent\"}\n"); return argc == 3 ? 2 : 0; }
    struct pv2_stack_window w;
    int window_status = pv2_stack_window(im.bytes, h.base, im.size, h.entry, 0, &w);
    struct pv2_idle_site idle = {0, 0, 0};
    int idle_found = pv2_find_vsync_idle(im.bytes, h.base, im.size, &idle);
    int stream = p->stream_config.chunk != 0xffffu;
    unsigned decisions = 0;
    struct pv2_resident_request req = {0};
    req.payload = p; req.layout = &lay; req.names = hooks.names; req.name_count = hooks.name_count; req.called_count = hooks.called_count;
    req.entries = hooks.entries; req.entry_count = hooks.entry_count; req.window = (struct pv2_range){w.start, w.end};
    req.mode = stream ? PV2_NEED_STREAM : PV2_NEED_DISC;
    req.use_idle = idle_found == 1; req.allow_window = w.end > w.start;
    req.scratch_bytes = stream ? 2352u + 1280u : 0;   /* launcher main.c STREAM_BUFFER + IRQ_STACK */
    req.notify = notice; req.context = &decisions;
    if (argc == 3) return replay(argv[2], &req, file, len, needed, addr);
    struct pv2_resident_result result = {0};
    int rc = pv2_resident_place(&req, needed, addr, &result);
    int bss_conflict = !rc && !result.in_libcd && h.bss_size && h.bss + h.bss_size > w.start;
    int mode = rc || bss_conflict ? 0 : result.in_libcd ? 1 : 2;
    printf("{\"mode\":%d,\"conditional\":true,\"assumptions\":\"boot; no modules or kernel ranges; mounted disc with raw data track\","
           "\"variant\":\"%s\",\"result\":%d,\"bss_conflict\":%s,\"load\":%u,\"bytes\":%u,\"scratch\":%u,\"scratch_bytes\":%u,"
           "\"stream\":%s,\"idle_found\":%d,\"use_idle\":%s,\"window_status\":%d,\"window\":[%u,%u],"
           "\"called_count\":%u,\"name_count\":%u,\"entry_count\":%u,\"dropped_uncalled\":%s,\"dropped_idle\":%s,\"tried_window\":%s,\"addr\":{",
           mode, p->name, rc, bss_conflict ? "true" : "false", load, result.need_bytes, result.scratch, req.scratch_bytes,
           stream ? "true" : "false", idle_found, result.use_idle ? "true" : "false", window_status, w.start, w.end,
           hooks.called_count, hooks.name_count, hooks.entry_count, decisions & (1u << PV2_RESIDENT_DROP_UNCALLED) ? "true" : "false",
           decisions & (1u << PV2_RESIDENT_DROP_IDLE) ? "true" : "false",
           decisions & (1u << PV2_RESIDENT_TRY_WINDOW) ? "true" : "false");
    int first = 1;
    if (!rc) for (uint32_t i = 0; i < p->chunk_count; ++i) if (needed[i]) {
        printf("%s\"%u\":%u", first ? "" : ",", i, addr[i]); first = 0;
    }
    printf("}}\n");
    return 0;
}
