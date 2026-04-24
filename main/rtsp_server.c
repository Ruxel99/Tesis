#include "rtsp_server.h"

#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <strings.h>
#include <errno.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"

static const char *TAG = "rtsp";

#define RTSP_PORT           8554
#define RTP_PT_JPEG         26
#define RTP_CLOCK_RATE      90000
#define FPS                 10
#define RTP_TS_INCREMENT    (RTP_CLOCK_RATE / FPS)
#define MAX_RTP_PAYLOAD     1400
#define RTP_HDR_SIZE        12
#define JPEG_RTP_HDR_SIZE   8
#define QTABLE_HDR_SIZE     4
#define QTABLE_ENTRIES      64
#define MAX_QTABLES         2

#define MAX_PKT_HDR         (RTP_HDR_SIZE + JPEG_RTP_HDR_SIZE + \
                             QTABLE_HDR_SIZE + MAX_QTABLES * QTABLE_ENTRIES)
#define MAX_PKT_SIZE        (MAX_PKT_HDR + MAX_RTP_PAYLOAD)
#define RTSP_BUF            1024
#define RSP_BUF             2048
#define FRAME_BUF_MAX       (100 * 1024)

typedef struct {
    uint8_t  tables[MAX_QTABLES][QTABLE_ENTRIES];
    uint8_t  n_tables;
    uint8_t  type;
    size_t   scan_offset;
    bool     valid;
} jpeg_info_t;

typedef struct {
    int                 rtsp_fd;
    int                 rtp_fd;
    struct sockaddr_in  rtp_peer;
    bool                playing;
    uint32_t            ssrc;
    uint16_t            seq;
    uint32_t            timestamp;
    char                session_id[20];
    uint8_t            *frame_buf;
} rtsp_session_t;

static void jpeg_parse(const uint8_t *buf, size_t len, jpeg_info_t *out)
{
    memset(out, 0, sizeof(*out));

    if (len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return;

    size_t pos = 2;

    while (pos + 3 < len) {

        if (buf[pos] != 0xFF) { pos++; continue; }
        uint8_t marker = buf[pos + 1];
        pos += 2;

        if (marker == 0xD8 || marker == 0xD9 ||
            (marker >= 0xD0 && marker <= 0xD7)) continue;

        if (pos + 2 > len) break;
        uint16_t seg_len = ((uint16_t)buf[pos] << 8) | buf[pos + 1];
        if (seg_len < 2 || pos + seg_len > len) break;

        if (marker == 0xDB) {
            size_t end = pos + seg_len;
            size_t p   = pos + 2;

            while (p < end && out->n_tables < MAX_QTABLES) {
                uint8_t qt_info   = buf[p++];
                uint8_t precision = (qt_info >> 4) & 0x0F;
                uint8_t table_id  =  qt_info       & 0x0F;

                size_t entry_size  = (precision == 0) ? 1 : 2;
                size_t table_bytes = QTABLE_ENTRIES * entry_size;

                if (p + table_bytes > end) break;

                uint8_t idx = (table_id < MAX_QTABLES) ? table_id
                                                        : out->n_tables;
                if (idx < MAX_QTABLES) {
                    if (precision == 0) {
                        memcpy(out->tables[idx], buf + p, QTABLE_ENTRIES);
                    } else {

                        for (int i = 0; i < QTABLE_ENTRIES; i++)
                            out->tables[idx][i] = buf[p + i * 2];
                    }
                    if (idx == out->n_tables) out->n_tables++;
                }
                p += table_bytes;
            }
        }

        else if (marker == 0xC0 || marker == 0xC2) {

            if (pos + 9 <= len) {
                uint8_t samp = buf[pos + 8];
                uint8_t v    = samp & 0x0F;

                out->type = (v == 1) ? 1 : 0;
            }
        }

        else if (marker == 0xDA) {
            out->scan_offset = pos + seg_len;
            out->valid = (out->n_tables > 0 &&
                          out->scan_offset < len);
            return;
        }

        pos += seg_len;
    }
}

static void rtsp_get_local_ip(char *buf, size_t len)
{
    esp_netif_ip_info_t ip_info = {0};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
        snprintf(buf, len, IPSTR, IP2STR(&ip_info.ip));
    else {
        strncpy(buf, "0.0.0.0", len);
        buf[len - 1] = '\0';
    }
}

static const char *rtsp_istr(const char *hay, const char *needle)
{
    if (!hay || !needle) return NULL;
    size_t nl = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, nl) == 0) return hay;
    return NULL;
}

static size_t build_rtp_hdr(uint8_t *out,
                              uint16_t seq, uint32_t ts, uint32_t ssrc,
                              uint32_t frag_off,
                              uint16_t w, uint16_t h,
                              bool marker,
                              bool first_pkt,
                              const jpeg_info_t *info)
{

    out[0]  = 0x80;
    out[1]  = (uint8_t)((marker ? 0x80 : 0x00) | RTP_PT_JPEG);
    out[2]  = (uint8_t)(seq >> 8);
    out[3]  = (uint8_t)(seq & 0xFF);
    out[4]  = (uint8_t)(ts >> 24);
    out[5]  = (uint8_t)(ts >> 16);
    out[6]  = (uint8_t)(ts >>  8);
    out[7]  = (uint8_t)(ts  & 0xFF);
    out[8]  = (uint8_t)(ssrc >> 24);
    out[9]  = (uint8_t)(ssrc >> 16);
    out[10] = (uint8_t)(ssrc >>  8);
    out[11] = (uint8_t)(ssrc  & 0xFF);

    uint8_t q = (first_pkt && info && info->valid) ? 255 : 63;

    out[12] = 0;
    out[13] = (uint8_t)(frag_off >> 16);
    out[14] = (uint8_t)(frag_off >>  8);
    out[15] = (uint8_t)(frag_off  & 0xFF);
    out[16] = (info && info->valid) ? info->type : 0;
    out[17] = q;
    out[18] = (uint8_t)(w / 8);
    out[19] = (uint8_t)(h / 8);

    size_t pos = RTP_HDR_SIZE + JPEG_RTP_HDR_SIZE;

    if (first_pkt && info && info->valid) {
        uint16_t tbl_bytes = (uint16_t)(info->n_tables * QTABLE_ENTRIES);

        out[pos + 0] = 0;
        out[pos + 1] = 0;
        out[pos + 2] = (uint8_t)(tbl_bytes >> 8);
        out[pos + 3] = (uint8_t)(tbl_bytes  & 0xFF);
        pos += QTABLE_HDR_SIZE;

        for (uint8_t t = 0; t < info->n_tables; t++) {
            memcpy(out + pos, info->tables[t], QTABLE_ENTRIES);
            pos += QTABLE_ENTRIES;
        }
    }

    return pos;
}

static void rtp_send_frame(rtsp_session_t *sess,
                            const uint8_t *jpeg_full, size_t total_len,
                            uint16_t w, uint16_t h)
{
    jpeg_info_t info;
    jpeg_parse(jpeg_full, total_len, &info);

    const uint8_t *payload     = jpeg_full;
    size_t         payload_len = total_len;

    uint8_t pkt[MAX_PKT_SIZE];
    size_t  offset    = 0;
    bool    first_pkt = true;

    while (offset < payload_len) {
        size_t remaining = payload_len - offset;

        size_t hdr_probe = RTP_HDR_SIZE + JPEG_RTP_HDR_SIZE;
        if (first_pkt && info.valid)
            hdr_probe += QTABLE_HDR_SIZE + info.n_tables * QTABLE_ENTRIES;

        size_t max_data = (MAX_PKT_SIZE > hdr_probe)
                          ? MAX_PKT_SIZE - hdr_probe
                          : 1;
        if (max_data > MAX_RTP_PAYLOAD) max_data = MAX_RTP_PAYLOAD;

        size_t chunk = (remaining > max_data) ? max_data : remaining;
        bool   last  = (chunk == remaining);

        uint32_t frag_off = (uint32_t)offset;
        size_t   hdr_len  = build_rtp_hdr(pkt,
                                           sess->seq, sess->timestamp, sess->ssrc,
                                           frag_off, w, h,
                                           last, first_pkt, &info);

        memcpy(pkt + hdr_len, payload + offset, chunk);

        sendto(sess->rtp_fd,
               pkt, (int)(hdr_len + chunk), 0,
               (struct sockaddr *)&sess->rtp_peer,
               sizeof(sess->rtp_peer));

        sess->seq++;
        offset    += chunk;
        first_pkt  = false;
    }

    sess->timestamp += RTP_TS_INCREMENT;
}

static void rtsp_client_task(void *pv)
{
    rtsp_session_t *sess = (rtsp_session_t *)pv;
    char req[RTSP_BUF];
    char rsp[RSP_BUF];
    char my_ip[24];
    bool done = false;

    sess->frame_buf = heap_caps_malloc(FRAME_BUF_MAX,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sess->frame_buf) sess->frame_buf = malloc(FRAME_BUF_MAX);
    if (!sess->frame_buf) {
        ESP_LOGE(TAG, "frame_buf alloc failed");
        goto cleanup;
    }

    sess->rtp_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sess->rtp_fd < 0) {
        ESP_LOGE(TAG, "UDP socket: %d", errno);
        goto cleanup;
    }

    {
        struct timeval tv = {.tv_sec = 30, .tv_usec = 0};
        setsockopt(sess->rtsp_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    rtsp_get_local_ip(my_ip, sizeof(my_ip));

    while (!done) {
        int n = recv(sess->rtsp_fd, req, RTSP_BUF - 1, 0);
        if (n <= 0) break;
        req[n] = '\0';

        char method[16] = {0}, url[128] = {0};
        sscanf(req, "%15s %127s", method, url);

        int cseq = 0;
        const char *cs = rtsp_istr(req, "CSeq:");
        if (cs) sscanf(cs + 5, " %d", &cseq);

        rsp[0] = '\0';

        if (strcmp(method, "OPTIONS") == 0) {
            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 200 OK\r\n"
                "CSeq: %d\r\n"
                "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN\r\n"
                "\r\n", cseq);

        } else if (strcmp(method, "DESCRIBE") == 0) {
            char sdp[400];
            snprintf(sdp, sizeof(sdp),
                "v=0\r\n"
                "o=- 0 0 IN IP4 %s\r\n"
                "s=FireHub ESP32-S3\r\n"
                "c=IN IP4 %s\r\n"
                "t=0 0\r\n"
                "m=video 0 RTP/AVP 26\r\n"
                "a=rtpmap:26 JPEG/90000\r\n"
                "a=framerate:%d\r\n"
                "a=control:rtsp://%s:%d/mjpeg/1\r\n",
                my_ip, my_ip, FPS, my_ip, RTSP_PORT);
            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 200 OK\r\n"
                "CSeq: %d\r\n"
                "Content-Base: rtsp://%s:%d/\r\n"
                "Content-Type: application/sdp\r\n"
                "Content-Length: %d\r\n"
                "\r\n%s",
                cseq, my_ip, RTSP_PORT, (int)strlen(sdp), sdp);

        } else if (strcmp(method, "SETUP") == 0) {
            int cli_rtp = 5004, cli_rtcp = 5005;
            const char *tp = rtsp_istr(req, "client_port=");
            if (tp) sscanf(tp + 12, "%d-%d", &cli_rtp, &cli_rtcp);

            struct sockaddr_in peer = {0};
            socklen_t plen = sizeof(peer);
            getpeername(sess->rtsp_fd, (struct sockaddr *)&peer, &plen);
            sess->rtp_peer          = peer;
            sess->rtp_peer.sin_port = htons((uint16_t)cli_rtp);

            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 200 OK\r\n"
                "CSeq: %d\r\n"
                "Session: %s\r\n"
                "Transport: RTP/AVP;unicast;"
                "client_port=%d-%d;server_port=5000-5001\r\n"
                "\r\n",
                cseq, sess->session_id, cli_rtp, cli_rtcp);

        } else if (strcmp(method, "PLAY") == 0) {
            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 200 OK\r\n"
                "CSeq: %d\r\n"
                "Session: %s\r\n"
                "RTP-Info: url=%s;seq=%u;rtptime=%u\r\n"
                "\r\n",
                cseq, sess->session_id, url,
                (unsigned)sess->seq, (unsigned)sess->timestamp);
            send(sess->rtsp_fd, rsp, strlen(rsp), 0);
            rsp[0] = '\0';

            sess->playing = true;
            while (sess->playing) {

                int nr = recv(sess->rtsp_fd, req,
                              RTSP_BUF - 1, MSG_DONTWAIT);
                if (nr > 0) {
                    req[nr] = '\0';
                    if (rtsp_istr(req, "TEARDOWN")) {
                        int tcseq = 0;
                        const char *tc = rtsp_istr(req, "CSeq:");
                        if (tc) sscanf(tc + 5, " %d", &tcseq);
                        char tear[128];
                        snprintf(tear, sizeof(tear),
                            "RTSP/1.0 200 OK\r\nCSeq: %d\r\n"
                            "Session: %s\r\n\r\n",
                            tcseq, sess->session_id);
                        send(sess->rtsp_fd, tear, strlen(tear), 0);
                        sess->playing = false;
                        break;
                    }
                } else if (nr == 0) {
                    sess->playing = false;
                    break;
                }

                size_t   flen = 0;
                uint16_t fw = 320, fh = 240;

                if (xSemaphoreTake(g_fb_mutex,
                                   pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (g_fb && g_fb->buf &&
                        g_fb->len > 0 &&
                        g_fb->len <= FRAME_BUF_MAX) {
                        memcpy(sess->frame_buf, g_fb->buf, g_fb->len);
                        flen = g_fb->len;
                        fw   = (uint16_t)g_fb->width;
                        fh   = (uint16_t)g_fb->height;
                    }
                    xSemaphoreGive(g_fb_mutex);
                }

                if (flen > 0)
                    rtp_send_frame(sess, sess->frame_buf, flen, fw, fh);

                vTaskDelay(pdMS_TO_TICKS(1000 / FPS));
            }
            done = true;

        } else if (strcmp(method, "TEARDOWN") == 0) {
            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 200 OK\r\n"
                "CSeq: %d\r\nSession: %s\r\n\r\n",
                cseq, sess->session_id);
            done = true;

        } else {
            snprintf(rsp, sizeof(rsp),
                "RTSP/1.0 405 Method Not Allowed\r\n"
                "CSeq: %d\r\n\r\n", cseq);
        }

        if (rsp[0] != '\0')
            send(sess->rtsp_fd, rsp, strlen(rsp), 0);
    }

cleanup:
    if (sess->rtp_fd  >= 0) close(sess->rtp_fd);
    if (sess->rtsp_fd >= 0) close(sess->rtsp_fd);
    if (sess->frame_buf) free(sess->frame_buf);
    free(sess);
    vTaskDelete(NULL);
}

static void rtsp_server_task(void *pv)
{
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv < 0) { ESP_LOGE(TAG, "socket: %d", errno); vTaskDelete(NULL); return; }

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_addr.s_addr = INADDR_ANY,
        .sin_port        = htons(RTSP_PORT),
    };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(srv, 3) < 0) {
        ESP_LOGE(TAG, "bind/listen: %d", errno);
        close(srv); vTaskDelete(NULL); return;
    }

    char ip[24];
    rtsp_get_local_ip(ip, sizeof(ip));
    ESP_LOGI(TAG, "rtsp://%s:%d/mjpeg/1  (Q=255, tablas dinámicas)", ip, RTSP_PORT);

    while (1) {
        struct sockaddr_in cli = {0};
        socklen_t clen = sizeof(cli);
        int cli_fd = accept(srv, (struct sockaddr *)&cli, &clen);
        if (cli_fd < 0) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        char cli_ip[24];
        inet_ntop(AF_INET, &cli.sin_addr, cli_ip, sizeof(cli_ip));
        ESP_LOGI(TAG, "cliente: %s", cli_ip);

        rtsp_session_t *sess = calloc(1, sizeof(rtsp_session_t));
        if (!sess) { close(cli_fd); continue; }

        sess->rtsp_fd   = cli_fd;
        sess->rtp_fd    = -1;
        sess->ssrc      = esp_random();
        sess->seq       = (uint16_t)(esp_random() & 0xFFFF);
        sess->timestamp = esp_random();
        snprintf(sess->session_id, sizeof(sess->session_id),
                 "%08lX", (unsigned long)esp_random());

        BaseType_t ret = xTaskCreatePinnedToCore(
            rtsp_client_task, "rtsp_cli", 8192, sess, 4, NULL, 1);
        if (ret != pdPASS) { ESP_LOGE(TAG, "task create"); close(cli_fd); free(sess); }
    }
}

esp_err_t rtsp_server_start(void)
{
    BaseType_t ret = xTaskCreatePinnedToCore(
        rtsp_server_task, "rtsp_srv", 4096, NULL, 4, NULL, 1);
    return (ret == pdPASS) ? ESP_OK : ESP_FAIL;
}
