/* SPDX-License-Identifier: GPL-2.0-only */
/* lwIP raw-API netif + minimal HTTP server for bootweb v2. */
#include "bw_net.h"
#include "bw_board.h"
#include "bw_eth.h"
#include "bw_time.h"
#include "bw_console.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"
#include "lwip/dhcp.h"
#include "lwip/timeouts.h"
#include "lwip/etharp.h"
#include "lwip/def.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"

static struct netif g_if;
static struct tcp_pcb *g_listen;
static uint8_t g_mac[6];
static int g_ready;
static uint32_t last_dhcp_ip;

u32_t sys_now(void)
{
    return (u32_t)bw_time_ms();
}

static err_t netif_linkoutput(struct netif *nif, struct pbuf *p)
{
    static uint8_t txbuf[1536] __attribute__((aligned(4)));
    (void)nif;
    if (!p || p->tot_len > sizeof(txbuf))
        return ERR_IF;
    if (p->len == p->tot_len)
        return bw_eth_send(p->payload, p->tot_len) == 0 ? ERR_OK : ERR_IF;
    if (pbuf_copy_partial(p, txbuf, p->tot_len, 0) != p->tot_len)
        return ERR_IF;
    return bw_eth_send(txbuf, p->tot_len) == 0 ? ERR_OK : ERR_IF;
}

static err_t netif_init_cb(struct netif *nif)
{
    nif->name[0] = 'b';
    nif->name[1] = 'w';
    nif->hwaddr_len = 6;
    for (int i = 0; i < 6; i++)
        nif->hwaddr[i] = g_mac[i];
    nif->mtu = 1500;
    nif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    nif->output = etharp_output;
    nif->linkoutput = netif_linkoutput;
    return ERR_OK;
}

static void eth_rx_cb(const uint8_t *frame, uint16_t len)
{
    struct pbuf *p;
    if (!g_ready || len < 14 || len > 1536)
        return;
    p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (!p)
        return;
    if (pbuf_take(p, frame, len) != ERR_OK || g_if.input(p, &g_if) != ERR_OK)
        pbuf_free(p);
}

/* ------------------------------ HTTP ---------------------------------- */

#include "bw_backup.h"
#include "bw_crc32.h"
#include "bw_flash.h"
#include "bw_layout.h"
#include "bw_meta.h"
#include "bw_nand.h"
#include "bw_sysupgrade.h"
#include "bw_util.h"
#include "bw_zswc.h"
#include "bw_ui_gz.h"

struct http_conn {
    struct tcp_pcb *pcb;
    uint8_t used;
    uint16_t len;
    char req[4096];
};
static struct http_conn g_conn;

#define HS_NONE 0
#define HS_PART 1
#define HS_FULL 2

struct http_stream {
    uint8_t mode;
    uint8_t footer_ready;
    struct tcp_pcb *pcb;
    uint32_t fl_off;
    uint32_t fl_rem;
    uint32_t block_left;
    uint32_t block_crc;
    uint32_t block_no;
    uint32_t footer_pos;
};
static struct http_stream g_stream;
#define BW_STREAM_CHUNK 16384u
static uint8_t g_stream_buf[BW_STREAM_CHUNK];
static uint8_t g_footer[BWBAK_FOOTER_SIZE];
static uint32_t g_block_crc[BW_FLASH_BLOCK_COUNT];
static uint64_t g_reboot_at;

#define UP_NONE      0
#define UP_SYSUPGRADE 1
#define UP_SLOT1_VHDR 2
#define UP_BOOTWEB    3

struct http_upload {
    uint8_t active;
    uint8_t pending;
    uint8_t kind;
    uint8_t want_reboot;
    uint8_t *dst;
    uint32_t total;
    uint32_t got;
    uint64_t process_at;
};
static struct http_upload g_upload;

static int req_wants_reboot(const char *req)
{
    const char *p = req;
    while (*p && *p != '\r' && *p != '\n') {
        if (bw_strncmp(p, "reboot=1", 8) == 0)
            return 1;
        p++;
    }
    return 0;
}

static void str_append(char *dst, uint16_t *pos, uint16_t cap, const char *s)
{
    while (*s && *pos + 1 < cap)
        dst[(*pos)++] = *s++;
    dst[*pos] = 0;
}

static void json_bool(char *dst, uint16_t *pos, uint16_t cap, int v)
{
    str_append(dst, pos, cap, v ? "true" : "false");
}

static void append_dec(char *dst, uint16_t *pos, uint16_t cap, uint32_t v)
{
    char tmp[12];
    int k = 0;
    if (!v)
        tmp[k++] = '0';
    while (v && k < (int)sizeof(tmp)) {
        tmp[k++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (k-- && *pos + 1 < cap)
        dst[(*pos)++] = tmp[k];
    if (*pos < cap)
        dst[*pos] = 0;
}

static void append_ip(char *dst, uint16_t *pos, uint16_t cap, u32_t ip)
{
    u32_t h = lwip_ntohl(ip);
    append_dec(dst, pos, cap, (h >> 24) & 0xffu);
    if (*pos + 1 < cap) dst[(*pos)++] = '.';
    append_dec(dst, pos, cap, (h >> 16) & 0xffu);
    if (*pos + 1 < cap) dst[(*pos)++] = '.';
    append_dec(dst, pos, cap, (h >> 8) & 0xffu);
    if (*pos + 1 < cap) dst[(*pos)++] = '.';
    append_dec(dst, pos, cap, h & 0xffu);
}

static int path_eq(const char *p, uint16_t n, const char *lit)
{
    uint16_t i = 0;
    while (lit[i] && i < n && p[i] == lit[i])
        i++;
    return i == n && lit[i] == 0;
}

static int path_prefix(const char *p, uint16_t n, const char *prefix, uint16_t *rest_len)
{
    uint16_t i = 0;
    while (prefix[i] && i < n && p[i] == prefix[i])
        i++;
    if (prefix[i] != 0 || i > n)
        return 0;
    if (rest_len)
        *rest_len = (uint16_t)(n - i);
    return 1;
}

static void http_close(struct http_conn *c)
{
    struct tcp_pcb *pcb = c->pcb;
    if (pcb && g_stream.pcb == pcb) {
        g_stream.mode = HS_NONE;
        g_stream.pcb = 0;
    }
    g_upload.active = 0;
    g_upload.pending = 0;
    c->used = 0;
    c->pcb = 0;
    c->len = 0;
    if (pcb) {
        tcp_arg(pcb, 0);
        tcp_recv(pcb, 0);
        tcp_err(pcb, 0);
        if (tcp_close(pcb) != ERR_OK)
            tcp_abort(pcb);
    }
}

/* Send a complete small response and close the connection. */
static void http_send_ex(struct http_conn *c, const char *status,
                         const char *ctype, const char *disposition,
                         const char *encoding,
                         const uint8_t *body, uint32_t body_len)
{
    static char hdr[512];
    uint16_t p = 0;
    struct tcp_pcb *pcb = c->pcb;
    int ok = 1;

    if (!pcb)
        return;
    if (body_len > 0xffffu) {
        bw_puts("[http] response body too large, closing\n");
        http_close(c);
        return;
    }
    str_append(hdr, &p, sizeof(hdr), "HTTP/1.1 ");
    str_append(hdr, &p, sizeof(hdr), status);
    str_append(hdr, &p, sizeof(hdr), "\r\nContent-Type: ");
    str_append(hdr, &p, sizeof(hdr), ctype);
    if (encoding) {
        str_append(hdr, &p, sizeof(hdr), "\r\nContent-Encoding: ");
        str_append(hdr, &p, sizeof(hdr), encoding);
        str_append(hdr, &p, sizeof(hdr), "\r\nVary: Accept-Encoding");
    }
    str_append(hdr, &p, sizeof(hdr), "\r\nContent-Length: ");
    append_dec(hdr, &p, sizeof(hdr), body_len);
    if (disposition) {
        str_append(hdr, &p, sizeof(hdr), "\r\nContent-Disposition: ");
        str_append(hdr, &p, sizeof(hdr), disposition);
    }
    str_append(hdr, &p, sizeof(hdr), "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n");
    if (tcp_write(pcb, hdr, p, TCP_WRITE_FLAG_COPY) != ERR_OK)
        ok = 0;
    if (ok && body_len &&
        tcp_write(pcb, body, (uint16_t)body_len, TCP_WRITE_FLAG_COPY) != ERR_OK)
        ok = 0;
    if (ok)
        tcp_output(pcb);
    if (!ok)
        bw_puts("[http] write failed, closing\n");
    http_close(c);
}

static void http_send(struct http_conn *c, const char *status,
                      const char *ctype, const char *disposition,
                      const uint8_t *body, uint32_t body_len)
{
    http_send_ex(c, status, ctype, disposition, 0, body, body_len);
}

static int http_stream_headers(struct http_conn *c, const char *ctype,
                               uint32_t total, const char *disposition)
{
    static char hdr[512];
    uint16_t p = 0;
    struct tcp_pcb *pcb = c->pcb;

    if (!pcb)
        return -1;
    str_append(hdr, &p, sizeof(hdr), "HTTP/1.1 200 OK\r\nContent-Type: ");
    str_append(hdr, &p, sizeof(hdr), ctype);
    str_append(hdr, &p, sizeof(hdr), "\r\nContent-Length: ");
    append_dec(hdr, &p, sizeof(hdr), total);
    if (disposition) {
        str_append(hdr, &p, sizeof(hdr), "\r\nContent-Disposition: ");
        str_append(hdr, &p, sizeof(hdr), disposition);
    }
    str_append(hdr, &p, sizeof(hdr), "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n");
    if (tcp_write(pcb, hdr, p, TCP_WRITE_FLAG_COPY) != ERR_OK)
        return -1;
    tcp_output(pcb);
    return 0;
}

static void http_stream_start_part(struct http_conn *c,
                                   const struct bw_backup_part *part)
{
    char disposition[64];
    uint16_t p = 0;

    str_append(disposition, &p, sizeof(disposition), "attachment; filename=\"");
    {
        const char *s = part->name;
        while (*s && (uint32_t)p + 1u < sizeof(disposition))
            disposition[p++] = *s++;
    }
    str_append(disposition, &p, sizeof(disposition), ".bin\"");
    if (http_stream_headers(c, "application/octet-stream", part->len,
                            disposition) != 0) {
        http_close(c);
        return;
    }
    g_stream.mode = HS_PART;
    g_stream.footer_ready = 0;
    g_stream.pcb = c->pcb;
    g_stream.fl_off = part->offset;
    g_stream.fl_rem = part->len;
    g_stream.block_left = 0;
    g_stream.block_crc = 0;
    g_stream.block_no = 0;
    g_stream.footer_pos = 0;
    bw_printf("[http] backup part %s off=0x%x len=0x%x\n",
              part->name, part->offset, part->len);
}

static void http_stream_start_full(struct http_conn *c)
{
    uint32_t total = BW_FLASH_SIZE + BWBAK_FOOTER_SIZE;
    if (http_stream_headers(c, "application/octet-stream", total,
                            "attachment; filename=\"z500-full.bwbak\"") != 0) {
        http_close(c);
        return;
    }
    g_stream.mode = HS_FULL;
    g_stream.footer_ready = 0;
    g_stream.pcb = c->pcb;
    g_stream.fl_off = 0;
    g_stream.fl_rem = BW_FLASH_SIZE;
    g_stream.block_left = BW_FLASH_BLOCK_SIZE;
    g_stream.block_crc = 0;
    g_stream.block_no = 0;
    g_stream.footer_pos = 0;
    bw_puts("[http] backup full .bwbak started (128 MiB + 8 KiB)\n");
}

/* Called from bw_net_poll() to feed the active download. */
static void http_stream_poll(void)
{
    struct tcp_pcb *pcb = g_stream.pcb;
    uint32_t snd, chunk;
    int rc;

    if (g_stream.mode == HS_NONE || !pcb)
        return;
    if (!g_conn.used || g_conn.pcb != pcb) {
        g_stream.mode = HS_NONE;
        g_stream.pcb = 0;
        return;
    }
    snd = tcp_sndbuf(pcb);
    if (!snd)
        return;

    if (g_stream.mode == HS_PART) {
        if (!g_stream.fl_rem) {
            bw_puts("[http] backup part complete\n");
            http_close(&g_conn);
            return;
        }
        chunk = g_stream.fl_rem > sizeof(g_stream_buf) ?
                (uint32_t)sizeof(g_stream_buf) : g_stream.fl_rem;
        if (snd < chunk)
            return;
        rc = bw_nand_read(g_stream.fl_off, g_stream_buf, chunk);
        if (rc) {
            bw_printf("[http] part read failed rc=%d off=0x%x\n",
                      rc, g_stream.fl_off);
            http_close(&g_conn);
            return;
        }
        if (tcp_write(pcb, g_stream_buf, (uint16_t)chunk,
                      TCP_WRITE_FLAG_COPY) != ERR_OK)
            return;
        tcp_output(pcb);
        g_stream.fl_off += chunk;
        g_stream.fl_rem -= chunk;
        if (!g_stream.fl_rem) {
            bw_puts("[http] backup part complete\n");
            http_close(&g_conn);
        }
        return;
    }

    if (g_stream.fl_rem) {
        chunk = g_stream.block_left > sizeof(g_stream_buf) ?
                (uint32_t)sizeof(g_stream_buf) : g_stream.block_left;
        if (snd < chunk)
            return;
        rc = bw_nand_read(g_stream.fl_off, g_stream_buf, chunk);
        if (rc) {
            bw_printf("[http] full read failed rc=%d off=0x%x\n",
                      rc, g_stream.fl_off);
            http_close(&g_conn);
            return;
        }
        if (tcp_write(pcb, g_stream_buf, (uint16_t)chunk,
                      TCP_WRITE_FLAG_COPY) != ERR_OK)
            return;
        tcp_output(pcb);
        g_stream.block_crc = bw_crc32_update(g_stream.block_crc,
                                             g_stream_buf, chunk);
        g_stream.fl_off += chunk;
        g_stream.fl_rem -= chunk;
        g_stream.block_left -= chunk;
        if (!g_stream.block_left) {
            if (g_stream.block_no < BW_FLASH_BLOCK_COUNT)
                g_block_crc[g_stream.block_no] = g_stream.block_crc;
            g_stream.block_no++;
            g_stream.block_left = BW_FLASH_BLOCK_SIZE;
            g_stream.block_crc = 0;
        }
        return;
    }

    if (!g_stream.footer_ready) {
        if (bw_backup_footer_build(g_footer, sizeof(g_footer), g_block_crc,
                                   BW_FLASH_BLOCK_COUNT, 0) == 0) {
            bw_puts("[http] footer build failed\n");
            http_close(&g_conn);
            return;
        }
        g_stream.footer_ready = 1;
        g_stream.footer_pos = 0;
    }
    if (g_stream.footer_pos < BWBAK_FOOTER_SIZE) {
        uint32_t left = BWBAK_FOOTER_SIZE - g_stream.footer_pos;
        chunk = left > 2048u ? 2048u : left;
        if (snd < chunk)
            return;
        if (tcp_write(pcb, g_footer + g_stream.footer_pos, (uint16_t)chunk,
                      TCP_WRITE_FLAG_COPY) != ERR_OK)
            return;
        tcp_output(pcb);
        g_stream.footer_pos += chunk;
        return;
    }
    bw_puts("[http] backup full complete\n");
    http_close(&g_conn);
}

static int find_header_end(const char *req, uint16_t len, uint16_t *end_out)
{
    for (uint16_t i = 0; i + 3 < len; i++) {
        if (req[i] == '\r' && req[i + 1] == '\n' &&
            req[i + 2] == '\r' && req[i + 3] == '\n') {
            *end_out = (uint16_t)(i + 4);
            return 1;
        }
    }
    return 0;
}

static uint8_t lower_ascii(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32) : c;
}

static int ci_prefix(const char *p, uint16_t avail, const char *lit)
{
    uint16_t i = 0;
    while (lit[i]) {
        if (i >= avail || lower_ascii((uint8_t)p[i]) != (uint8_t)lit[i])
            return 0;
        i++;
    }
    return 1;
}

static int parse_content_length(const char *req, uint16_t hdr_end, uint32_t *out)
{
    uint16_t pos = 0;
    int have_cl = 0;
    uint32_t cl_val = 0;

    while (pos + 1 < hdr_end && !(req[pos] == '\r' && req[pos + 1] == '\n'))
        pos++;
    if (pos + 1 >= hdr_end)
        return -1;
    pos += 2;
    while (pos < hdr_end) {
        uint16_t start = pos;
        uint16_t end;
        while (pos + 1 < hdr_end && !(req[pos] == '\r' && req[pos + 1] == '\n'))
            pos++;
        end = pos;
        if (end == start)
            break;
        if (ci_prefix(req + start, (uint16_t)(end - start), "transfer-encoding:"))
            return -3;
        if (ci_prefix(req + start, (uint16_t)(end - start), "content-length:")) {
            uint16_t p = (uint16_t)(start + 15);
            uint32_t v = 0;
            int digits = 0;
            while (p < end && (req[p] == ' ' || req[p] == '\t'))
                p++;
            while (p < end && req[p] >= '0' && req[p] <= '9') {
                if (v > 0x00ffffffu)
                    return -2;
                v = v * 10u + (uint32_t)(req[p] - '0');
                p++;
                digits = 1;
            }
            while (p < end && (req[p] == ' ' || req[p] == '\t'))
                p++;
            if (!digits || p != end)
                return -1;
            if (have_cl && v != cl_val)
                return -2;
            have_cl = 1;
            cl_val = v;
        }
        pos = (uint16_t)(end + 2);
    }
    if (have_cl) {
        *out = cl_val;
        return 0;
    }
    return -1;
}

static void http_send_error(struct http_conn *c, const char *status,
                            const char *code, int rc)
{
    static char b[192];
    uint16_t p = 0;
    str_append(b, &p, sizeof(b), "{\"error\":\"");
    str_append(b, &p, sizeof(b), code);
    str_append(b, &p, sizeof(b), "\",\"rc\":");
    append_dec(b, &p, sizeof(b), (uint32_t)rc);
    str_append(b, &p, sizeof(b), "}");
    http_send(c, status, "application/json", 0, (const uint8_t *)b, p);
}

static void http_upload_finish(struct http_conn *c);
static void http_upload_process(struct http_conn *c);

static void http_start_upload(struct http_conn *c, uint8_t kind,
                              uint32_t max_len)
{
    uint16_t hdr_end = 0;
    uint32_t cl = 0;
    int rc;

    if (!find_header_end(c->req, c->len, &hdr_end) || hdr_end > c->len) {
        http_send_error(c, "400 Bad Request", "bad_request", -1);
        return;
    }
    if (max_len > BW_RAM_UPLOAD_SIZE)
        max_len = BW_RAM_UPLOAD_SIZE;
    rc = parse_content_length(c->req, hdr_end, &cl);
    if (rc || cl == 0) {
        http_send_error(c, "411 Length Required",
                        rc == -3 ? "chunked_not_supported" : "content_length_required",
                        rc);
        return;
    }
    if (cl > max_len) {
        http_send_error(c, "413 Payload Too Large", "too_large", (int)cl);
        return;
    }
    if ((uint32_t)c->len - hdr_end > cl) {
        http_send_error(c, "400 Bad Request", "body_too_long", (int)cl);
        return;
    }
    g_upload.active = 1;
    g_upload.kind = kind;
    g_upload.want_reboot = (uint8_t)(req_wants_reboot(c->req) ? 1 : 0);
    g_upload.dst = (uint8_t *)(uintptr_t)BW_RAM_UPLOAD_BASE;
    g_upload.total = cl;
    g_upload.got = 0;
    if (c->len > hdr_end) {
        uint32_t extra = (uint32_t)c->len - hdr_end;
        bw_memcpy(g_upload.dst, c->req + hdr_end, extra);
        g_upload.got = extra;
    }
    c->len = 0;
    bw_printf("[http] upload start kind=%u total=%u\n", (unsigned)kind,
              (unsigned)cl);
    if (g_upload.got == g_upload.total)
        http_upload_finish(c);
}

static void handle_upload_sysupgrade(struct http_conn *c, uint32_t len,
                                     uint8_t want_reboot)
{
    const uint8_t *buf = (const uint8_t *)(uintptr_t)BW_RAM_UPLOAD_BASE;
    struct bw_sysupgrade s;
    uint32_t fs_crc = 0;
    int rc, from_stock;
    static char body[256];
    uint16_t bpos = 0;

    rc = bw_sysupgrade_parse(buf, len, &s);
    if (rc) {
        bw_meta_note(BW_META_OP_SYSUPGRADE, rc, "sysupgrade parse failed");
        http_send_error(c, "422 Unprocessable Entity", "sysupgrade_parse_failed", rc);
        return;
    }
    rc = bw_flash_region_crc(BW_SLOT2_FS_OFFSET, BW_SLOT2_FS_SIZE, &fs_crc);
    if (rc || fs_crc != BW_SLOT2_FS_CRC) {
        bw_meta_note(BW_META_OP_SYSUPGRADE, rc ? rc : -1,
                     "slot2 fs precheck failed");
        http_send_error(c, "422 Unprocessable Entity", "slot2_fs_precheck_failed",
                        rc ? rc : (int)fs_crc);
        return;
    }
    bw_puts("[sysupgrade] writing openwrt\n");
    rc = bw_flash_write_region("openwrt", s.root, s.root_len);
    if (rc) {
        bw_meta_note(BW_META_OP_SYSUPGRADE, rc, "openwrt write failed");
        http_send_error(c, "500 Internal Server Error", "openwrt_write_failed", rc);
        return;
    }
    bw_puts("[sysupgrade] writing kernel2\n");
    rc = bw_flash_write_region("kernel2", s.kernel, s.kernel_len);
    if (rc) {
        bw_meta_note(BW_META_OP_SYSUPGRADE, rc, "kernel2 write failed");
        http_send_error(c, "500 Internal Server Error", "kernel2_write_failed", rc);
        return;
    }
    bw_puts("[sysupgrade] writing slot2_vhdr\n");
    rc = bw_flash_write_region("slot2_vhdr", s.vhdr, s.vhdr_len);
    if (rc) {
        bw_meta_note(BW_META_OP_SYSUPGRADE, rc, "slot2 vhdr write failed");
        http_send_error(c, "500 Internal Server Error", "slot2_vhdr_write_failed", rc);
        return;
    }
    from_stock = bw_flash_header_present(BW_SLOT1_VHDR_OFFSET) ? 1 : 0;
    if (from_stock) {
        rc = bw_flash_erase_region("slot1_commit");
        if (rc) {
            bw_meta_note(BW_META_OP_SYSUPGRADE, rc, "slot1_commit erase failed");
            http_send_error(c, "500 Internal Server Error", "slot1_commit_erase_failed", rc);
            return;
        }
    }
    bw_meta_note(BW_META_OP_SYSUPGRADE, 0,
                 from_stock ? "installed zwrt from stock" : "zwrt upgraded");
    str_append(body, &bpos, sizeof(body), "{\"ok\":true,\"active_slot\":\"zwrt\","
               "\"root_len\":"); append_dec(body, &bpos, sizeof(body), s.root_len);
    str_append(body, &bpos, sizeof(body), ",\"kernel_len\":"); append_dec(body, &bpos, sizeof(body), s.kernel_len);
    str_append(body, &bpos, sizeof(body), ",\"vhdr_len\":"); append_dec(body, &bpos, sizeof(body), s.vhdr_len);
    str_append(body, &bpos, sizeof(body), ",\"switch_from_stock\":");
    str_append(body, &bpos, sizeof(body), from_stock ? "true" : "false");
    str_append(body, &bpos, sizeof(body), ",\"reboot\":");
    str_append(body, &bpos, sizeof(body), want_reboot ? "true" : "false");
    str_append(body, &bpos, sizeof(body), "}");
    if (want_reboot)
        g_reboot_at = bw_time_ms() + 1500u;
    http_send(c, "200 OK", "application/json", 0, (const uint8_t *)body, bpos);
    bw_puts("[sysupgrade] done\n");
}

static void handle_upload_slot1_vhdr(struct http_conn *c, uint32_t len)
{
    const uint8_t *buf = (const uint8_t *)(uintptr_t)BW_RAM_UPLOAD_BASE;
    static char body[128];
    uint16_t bpos = 0;
    int rc;

    if (len != 512u) {
        http_send_error(c, "422 Unprocessable Entity", "slot1_vhdr_bad_size", (int)len);
        return;
    }
    rc = bw_flash_validate_vhdr_blob(buf, 0x00700000u, 1);
    if (rc) {
        bw_meta_note(BW_META_OP_NONE, rc, "slot1 vhdr upload invalid");
        http_send_error(c, "422 Unprocessable Entity", "slot1_vhdr_invalid", rc);
        return;
    }
    bw_meta_set_slot1_vhdr(buf);
    rc = bw_meta_note(BW_META_OP_NONE, 0, "slot1 vhdr backup saved");
    if (rc) {
        http_send_error(c, "500 Internal Server Error", "meta_save_failed", rc);
        return;
    }
    str_append(body, &bpos, sizeof(body), "{\"ok\":true,\"slot1_backup\":true}");
    http_send(c, "200 OK", "application/json", 0, (const uint8_t *)body, bpos);
}

static void handle_upload_bootweb(struct http_conn *c, uint32_t len,
                                  uint8_t want_reboot)
{
    const uint8_t *buf = (const uint8_t *)(uintptr_t)BW_RAM_UPLOAD_BASE;
    struct bw_zswc_info info;
    static char body[192];
    uint16_t bpos = 0;
    int rc;

    if (len <= BW_ZSWC_HDR_SIZE || len > BW_SLOTC_IMAGE_SIZE) {
        http_send_error(c, "422 Unprocessable Entity", "bootweb_bad_size", (int)len);
        return;
    }
    rc = bw_zswc_validate(buf, BW_SLOTC_PAYLOAD_MAX, 1, &info);
    if (rc) {
        http_send_error(c, "422 Unprocessable Entity", "zswc_validate_failed", rc);
        return;
    }
    if (info.payload_len != len - BW_ZSWC_HDR_SIZE) {
        http_send_error(c, "422 Unprocessable Entity", "zswc_payload_len_mismatch",
                        (int)info.payload_len);
        return;
    }
    rc = bw_zswc_check_payload(buf, buf + BW_ZSWC_HDR_SIZE,
                               len - BW_ZSWC_HDR_SIZE, &info);
    if (rc) {
        http_send_error(c, "422 Unprocessable Entity", "zswc_payload_crc_failed", rc);
        return;
    }
    rc = bw_flash_write_slotc_image(buf, len);
    if (rc) {
        bw_meta_note(BW_META_OP_SELF_UPGRADE, rc, "slotc self-upgrade write failed");
        http_send_error(c, "500 Internal Server Error", "slotc_write_failed", rc);
        return;
    }
    bw_meta_note(BW_META_OP_SELF_UPGRADE, 0, "bootweb slotc image updated");
    str_append(body, &bpos, sizeof(body), "{\"ok\":true,\"slotc_written\":");
    append_dec(body, &bpos, sizeof(body), len);
    str_append(body, &bpos, sizeof(body), ",\"payload_crc32\":");
    append_dec(body, &bpos, sizeof(body), info.payload_crc32);
    str_append(body, &bpos, sizeof(body), ",\"build_id\":\"");
    str_append(body, &bpos, sizeof(body), info.build_id);
    str_append(body, &bpos, sizeof(body), "\",\"reboot\":");
    str_append(body, &bpos, sizeof(body), want_reboot ? "true" : "false");
    str_append(body, &bpos, sizeof(body), "}");
    if (want_reboot)
        g_reboot_at = bw_time_ms() + 1500u;
    http_send(c, "200 OK", "application/json", 0, (const uint8_t *)body, bpos);
}

/* Called from the lwIP recv callback: only flag completion so that the TCP
 * ACK for the final body segment is sent and new RX packets are not blocked
 * during the long NAND work. Heavy work runs from bw_net_poll(). */
static void http_upload_finish(struct http_conn *c)
{
    (void)c;
    g_upload.active = 0;
    g_upload.pending = 1;
    g_upload.process_at = bw_time_ms() + 400u;
    bw_printf("[http] upload complete kind=%u len=%u\n",
              (unsigned)g_upload.kind, (unsigned)g_upload.got);
}

static void http_upload_process(struct http_conn *c)
{
    uint8_t kind = g_upload.kind;
    uint8_t want_reboot = g_upload.want_reboot;
    uint32_t len = g_upload.got;

    if (kind == UP_SYSUPGRADE)
        handle_upload_sysupgrade(c, len, want_reboot);
    else if (kind == UP_SLOT1_VHDR)
        handle_upload_slot1_vhdr(c, len);
    else if (kind == UP_BOOTWEB)
        handle_upload_bootweb(c, len, want_reboot);
    else
        http_send_error(c, "400 Bad Request", "unknown_upload", -1);
}

static void http_handle(struct http_conn *c)
{
    static char body[4096];
    uint16_t bpos = 0;
    const char *path = c->req;
    uint16_t plen;
    int is_post = bw_strncmp(c->req, "POST ", 5) == 0;
    int want_reboot = req_wants_reboot(c->req);

    while (*path && *path != ' ')
        path++;
    while (*path == ' ')
        path++;
    {
        const char *p = path;
        while (*p && *p != ' ' && *p != '\r' && *p != '\n' && *p != '?')
            p++;
        plen = (uint16_t)(p - path);
    }
    if (plen >= 512)
        plen = 511;

    if (path_eq(path, plen, "/")) {
        http_send_ex(c, "200 OK", "text/html; charset=utf-8", 0, "gzip",
                     bw_ui_gz, BW_UI_GZ_LEN);
    } else if (path_eq(path, plen, "/api/status")) {
        const struct bw_meta *m = bw_meta_get();
        int s1 = bw_flash_header_present(BW_SLOT1_VHDR_OFFSET);
        int s2 = bw_flash_header_present(BW_SLOT2_VHDR_OFFSET);
        str_append(body, &bpos, sizeof(body),
                   "{\"model\":\"ZXHN Z500\",\"board\":\"zx279128s-z500\","
                   "\"version\":\"bootweb-v2-dev\",\"ip\":\"");
        append_ip(body, &bpos, sizeof(body),
                  ip4_addr_get_u32(netif_ip4_addr(&g_if)));
        str_append(body, &bpos, sizeof(body),
                   "\",\"active_slot\":\"");
        str_append(body, &bpos, sizeof(body), s1 ? "stock" : "zwrt");
        str_append(body, &bpos, sizeof(body), "\",\"slot1_vhdr\":");
        json_bool(body, &bpos, sizeof(body), s1);
        str_append(body, &bpos, sizeof(body), ",\"slot2_vhdr\":");
        json_bool(body, &bpos, sizeof(body), s2);
        str_append(body, &bpos, sizeof(body), ",\"slot1_backup\":");
        json_bool(body, &bpos, sizeof(body), m->slot1_vhdr_valid ? 1 : 0);
        str_append(body, &bpos, sizeof(body), ",\"meta_seq\":");
        append_dec(body, &bpos, sizeof(body), m->seq);
        str_append(body, &bpos, sizeof(body), ",\"bootweb\":\"ready\"");
#ifndef BW_WRITE_DISABLED
        str_append(body, &bpos, sizeof(body), ",\"write_mode\":\"enabled\"}");
#else
        str_append(body, &bpos, sizeof(body), ",\"write_mode\":\"disabled\"}");
#endif
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/partitions")) {
        const struct bw_flash_region *regions;
        unsigned count = 0, i;
        regions = bw_layout_regions(&count);
        str_append(body, &bpos, sizeof(body),
                   "{\"flash_size\":134217728,\"block_size\":131072,\"regions\":[");
        for (i = 0; i < count; i++) {
            if (i)
                str_append(body, &bpos, sizeof(body), ",");
            str_append(body, &bpos, sizeof(body), "{\"name\":\"");
            str_append(body, &bpos, sizeof(body), regions[i].name);
            str_append(body, &bpos, sizeof(body), "\",\"offset\":");
            append_dec(body, &bpos, sizeof(body), regions[i].offset);
            str_append(body, &bpos, sizeof(body), ",\"size\":");
            append_dec(body, &bpos, sizeof(body), regions[i].size);
            str_append(body, &bpos, sizeof(body), ",\"flags\":");
            append_dec(body, &bpos, sizeof(body), regions[i].flags);
            str_append(body, &bpos, sizeof(body), ",\"writable\":");
            str_append(body, &bpos, sizeof(body),
                       (regions[i].write_class && (regions[i].flags & BW_REGION_WRITABLE)) ?
                       "true" : "false");
            str_append(body, &bpos, sizeof(body), "}");
        }
        str_append(body, &bpos, sizeof(body), "]}");
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/logs")) {
        const struct bw_meta *m = bw_meta_get();
        str_append(body, &bpos, sizeof(body), "{\"last_op\":");
        append_dec(body, &bpos, sizeof(body), m->last_op);
        str_append(body, &bpos, sizeof(body), ",\"last_rc\":");
        append_dec(body, &bpos, sizeof(body), (uint32_t)m->last_rc);
        str_append(body, &bpos, sizeof(body), ",\"last_msg\":\"");
        str_append(body, &bpos, sizeof(body), m->last_msg);
        str_append(body, &bpos, sizeof(body), "\"}");
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/upgrade/zwrt")) {
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        http_start_upload(c, UP_SYSUPGRADE, BW_RAM_UPLOAD_SIZE);
    } else if (path_eq(path, plen, "/api/slot1-vhdr")) {
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        http_start_upload(c, UP_SLOT1_VHDR, 512u);
    } else if (path_eq(path, plen, "/api/bootweb/upgrade")) {
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        http_start_upload(c, UP_BOOTWEB, BW_SLOTC_IMAGE_SIZE);
    } else if (path_eq(path, plen, "/api/switch/stock")) {
        const struct bw_meta *m = bw_meta_get();
        int rc;
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        if (!m->slot1_vhdr_valid) {
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"no_slot1_vhdr_backup\"}");
            http_send(c, "409 Conflict", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        rc = bw_flash_validate_vhdr_blob(m->slot1_vhdr, 0x00700000u, 1);
        if (rc) {
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"slot1_precheck_failed\",\"rc\":");
            append_dec(body, &bpos, sizeof(body), (uint32_t)rc);
            str_append(body, &bpos, sizeof(body), "}");
            http_send(c, "422 Unprocessable Entity", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        rc = bw_flash_write_region_offset("slot1_commit", 0,
                                          m->slot1_vhdr, 512);
        if (rc) {
            bw_meta_note(BW_META_OP_SWITCH_STOCK, rc, "switch stock write failed");
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"write_failed\",\"rc\":");
            append_dec(body, &bpos, sizeof(body), (uint32_t)rc);
            str_append(body, &bpos, sizeof(body), "}");
            http_send(c, "500 Internal Server Error", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        bw_meta_note(BW_META_OP_SWITCH_STOCK, 0, "switch to stock committed");
        if (want_reboot)
            g_reboot_at = bw_time_ms() + 1500u;
        str_append(body, &bpos, sizeof(body),
                   "{\"ok\":true,\"active_slot\":\"stock\",\"reboot\":");
        json_bool(body, &bpos, sizeof(body), want_reboot);
        str_append(body, &bpos, sizeof(body), "}");
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/switch/zwrt")) {
        uint32_t fs_crc = 0;
        int rc;
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        rc = bw_flash_validate_slot_header(BW_SLOT2_VHDR_OFFSET,
                                           BW_KERNEL2_OFFSET, 1);
        if (rc) {
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"slot2_kernel_precheck_failed\",\"rc\":");
            append_dec(body, &bpos, sizeof(body), (uint32_t)rc);
            str_append(body, &bpos, sizeof(body), "}");
            http_send(c, "422 Unprocessable Entity", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        rc = bw_flash_region_crc(BW_SLOT2_FS_OFFSET, BW_SLOT2_FS_SIZE, &fs_crc);
        if (rc || fs_crc != BW_SLOT2_FS_CRC) {
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"slot2_fs_precheck_failed\",\"crc\":");
            append_dec(body, &bpos, sizeof(body), fs_crc);
            str_append(body, &bpos, sizeof(body), "}");
            http_send(c, "422 Unprocessable Entity", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        rc = bw_flash_erase_region("slot1_commit");
        if (rc) {
            bw_meta_note(BW_META_OP_SWITCH_ZWRT, rc, "switch zwrt erase failed");
            str_append(body, &bpos, sizeof(body),
                       "{\"error\":\"erase_failed\",\"rc\":");
            append_dec(body, &bpos, sizeof(body), (uint32_t)rc);
            str_append(body, &bpos, sizeof(body), "}");
            http_send(c, "500 Internal Server Error", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        bw_meta_note(BW_META_OP_SWITCH_ZWRT, 0, "switch to zwrt committed");
        if (want_reboot)
            g_reboot_at = bw_time_ms() + 1500u;
        str_append(body, &bpos, sizeof(body),
                   "{\"ok\":true,\"active_slot\":\"zwrt\",\"reboot\":");
        json_bool(body, &bpos, sizeof(body), want_reboot);
        str_append(body, &bpos, sizeof(body), "}");
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/reboot")) {
        if (!is_post) {
            str_append(body, &bpos, sizeof(body), "{\"error\":\"post_required\"}");
            http_send(c, "405 Method Not Allowed", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        g_reboot_at = bw_time_ms() + 1500u;
        str_append(body, &bpos, sizeof(body), "{\"ok\":true,\"reboot\":true}");
        http_send(c, "200 OK", "application/json", 0,
                  (const uint8_t *)body, bpos);
    } else if (path_eq(path, plen, "/api/backup/full")) {
        http_stream_start_full(c);
    } else if (plen > 17 &&
               path_prefix(path, plen, "/api/backup/part/", 0)) {
        struct bw_backup_part part;
        char id[24];
        uint16_t id_len = (uint16_t)(plen - 17);
        uint16_t rest_len = 0;
        (void)path_prefix(path, plen, "/api/backup/part/", &rest_len);
        if (!rest_len || id_len >= sizeof(id)) {
            bpos = 0;
            str_append(body, &bpos, sizeof(body), "{\"error\":\"bad_part\"}");
            http_send(c, "400 Bad Request", "application/json", 0,
                      (const uint8_t *)body, bpos);
            return;
        }
        for (uint16_t i = 0; i < id_len; i++)
            id[i] = path[17 + i];
        id[id_len] = 0;
        if (bw_backup_resolve_part(id, &part) != 0) {
            bpos = 0;
            str_append(body, &bpos, sizeof(body), "{\"error\":\"not_found\"}");
            http_send(c, "404 Not Found", "application/json", 0,
                      (const uint8_t *)body, bpos);
        } else {
            http_stream_start_part(c, &part);
        }
    } else {
        str_append(body, &bpos, sizeof(body), "not found\n");
        http_send(c, "404 Not Found", "text/plain; charset=utf-8", 0,
                  (const uint8_t *)body, bpos);
    }
}

static err_t http_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct http_conn *c = (struct http_conn *)arg;
    (void)err;
    if (!c || !p) {
        if (c)
            http_close(c);
        return ERR_OK;
    }
    tcp_recved(pcb, p->tot_len);
    if (g_stream.mode != HS_NONE) {
        pbuf_free(p);
        return ERR_OK;
    }
    if (g_upload.pending) {
        pbuf_free(p);
        return ERR_OK;
    }
    if (g_upload.active) {
        if (!c->used || p->tot_len > g_upload.total - g_upload.got) {
            pbuf_free(p);
            http_close(c);
            return ERR_OK;
        }
        if (pbuf_copy_partial(p, g_upload.dst + g_upload.got,
                              p->tot_len, 0) != p->tot_len) {
            pbuf_free(p);
            http_close(c);
            return ERR_OK;
        }
        g_upload.got += p->tot_len;
        pbuf_free(p);
        if (g_upload.got == g_upload.total)
            http_upload_finish(c);
        return ERR_OK;
    }
    if (!c->used || c->len + p->tot_len >= sizeof(c->req)) {
        pbuf_free(p);
        http_close(c);
        return ERR_OK;
    }
    if (pbuf_copy_partial(p, c->req + c->len, p->tot_len, 0) != p->tot_len) {
        pbuf_free(p);
        http_close(c);
        return ERR_OK;
    }
    c->len += p->tot_len;
    c->req[c->len] = 0;
    pbuf_free(p);
    {
        uint16_t hdr_end = 0;
        if (find_header_end(c->req, c->len, &hdr_end)) {
            /* Acknowledge the request immediately.  Some handlers (switch
             * zwrt validates the 17 MiB slot2 filesystem, sysupgrade writes
             * flash) block the main loop for several seconds; without an
             * early ACK the peer retransmits and eventually resets the TCP
             * connection before our HTTP response is emitted. */
            pcb->flags |= TF_ACK_NOW;
            tcp_output(pcb);
            http_handle(c);
            return ERR_OK;
        }
    }
    return ERR_OK;
}

static void http_err_cb(void *arg, err_t err)
{
    struct http_conn *c = (struct http_conn *)arg;
    (void)err;
    g_upload.active = 0;
    g_upload.pending = 0;
    if (c) {
        if (c->pcb && g_stream.pcb == c->pcb) {
            g_stream.mode = HS_NONE;
            g_stream.pcb = 0;
        }
        c->used = 0;
        c->pcb = 0;
        c->len = 0;
    }
}

static err_t http_accept_cb(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK)
        return err;
    if (g_conn.used) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    g_conn.pcb = pcb;
    g_conn.used = 1;
    g_conn.len = 0;
    tcp_arg(pcb, &g_conn);
    tcp_recv(pcb, http_recv_cb);
    tcp_err(pcb, http_err_cb);
    tcp_nagle_disable(pcb);
    return ERR_OK;
}

int bw_net_ready(void)
{
    return g_ready;
}

static void print_ip(u32_t ip)
{
    u32_t h = lwip_ntohl(ip);
    bw_printf("%u.%u.%u.%u",
              (unsigned)((h >> 24) & 0xffu), (unsigned)((h >> 16) & 0xffu),
              (unsigned)((h >> 8) & 0xffu), (unsigned)(h & 0xffu));
}

void bw_net_print_ip(void)
{
    u32_t ip = 0;
    if (g_ready)
        ip = ip4_addr_get_u32(netif_ip4_addr(&g_if));
    bw_puts("[net] DHCP ip=");
    if (ip) {
        print_ip(ip);
        bw_puts(" mask=");
        print_ip(ip4_addr_get_u32(netif_ip4_netmask(&g_if)));
        bw_puts(" gw=");
        print_ip(ip4_addr_get_u32(netif_ip4_gw(&g_if)));
    } else {
        bw_puts("0.0.0.0 (waiting)");
    }
    bw_printf(" link_mask=%d\n", bw_eth_link_up_mask());
}

int bw_net_init(const uint8_t mac[6])
{
    ip4_addr_t ip, mask, gw;
    struct tcp_pcb *pcb;
    err_t err;

    for (int i = 0; i < 6; i++)
        g_mac[i] = mac[i];
    bw_eth_set_rx_cb(eth_rx_cb);
    lwip_init();
    IP4_ADDR(&ip, 0, 0, 0, 0);
    IP4_ADDR(&mask, 0, 0, 0, 0);
    IP4_ADDR(&gw, 0, 0, 0, 0);
    if (!netif_add(&g_if, &ip, &mask, &gw, 0, netif_init_cb, ethernet_input))
        return -1;
    netif_set_default(&g_if);
    netif_set_up(&g_if);
    netif_set_link_up(&g_if);
    pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb)
        return -1;
    if (tcp_bind(pcb, IP4_ADDR_ANY, 80) != ERR_OK) {
        tcp_abort(pcb);
        return -1;
    }
    g_listen = tcp_listen_with_backlog_and_err(pcb, 2, &err);
    if (!g_listen) {
        tcp_abort(pcb);
        return -1;
    }
    tcp_accept(g_listen, http_accept_cb);
    g_ready = 1;
    if (dhcp_start(&g_if) != ERR_OK)
        bw_puts("[net] dhcp_start failed\n");
    else
        bw_puts("[net] DHCP client started; HTTP listens on :80\n");
    return 0;
}

void bw_net_poll(void)
{
    static uint64_t last_check;
    uint64_t now;
    bw_eth_poll();
    if (!g_ready)
        return;
    sys_check_timeouts();
    if (g_upload.pending && bw_time_ms() >= g_upload.process_at) {
        g_upload.pending = 0;
        if (g_conn.used)
            http_upload_process(&g_conn);
    }
    http_stream_poll();
    now = bw_time_ms();
    if (g_reboot_at && now >= g_reboot_at) {
        g_reboot_at = 0;
        bw_board_reboot();
    }
    if (now - last_check >= 500) {
        u32_t ip = ip4_addr_get_u32(netif_ip4_addr(&g_if));
        last_check = now;
        if (ip && ip != last_dhcp_ip) {
            last_dhcp_ip = ip;
            bw_puts("[net] DHCP lease acquired: ");
            print_ip(ip);
            bw_puts(" -> http://");
            print_ip(ip);
            bw_puts("/\n");
        }
    }
}