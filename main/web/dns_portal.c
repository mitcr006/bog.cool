#include "web/dns_portal.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <string.h>
#include <sys/time.h>

static const char *TAG = "bog_dns";
static volatile bool s_stop_req = false;
static volatile bool s_running  = false;
static TaskHandle_t  s_task     = NULL;

static int parse_question_end(const uint8_t *pkt, int len, uint16_t *out_qtype)
{
    if (len < 12) return -1;
    int pos = 12;
    while (pos < len) {
        uint8_t label_len = pkt[pos];
        if (label_len == 0) {
            pos++;
            break;
        }
        if ((label_len & 0xC0) == 0xC0) {
            /* Compression pointer terminates the name */
            if (pos + 2 > len) return -1;
            pos += 2;
            break;
        }
        pos += 1 + (int)label_len;
        if (pos > len) return -1;
    }
    if (pos + 4 > len) return -1;
    if (out_qtype) {
        *out_qtype = (uint16_t)((pkt[pos] << 8) | pkt[pos + 1]);
    }
    return pos + 4; /* include QTYPE (2) + QCLASS (2) */
}

static void dns_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create DNS socket: errno %d", errno);
        s_running = false;
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(53);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        ESP_LOGE(TAG, "Failed to bind UDP/53: errno %d", errno);
        close(sock);
        s_running = false;
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Captive DNS portal started on UDP/53 -> 192.168.4.1");

    uint8_t rx[512];
    uint8_t tx[512];

    while (!s_stop_req) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &from_len);
        if (len < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (len < 12) continue;

        /* Only respond to standard queries (QR == 0) with at least one question */
        if ((rx[2] & 0x80) != 0) continue;
        uint16_t qdcount = (uint16_t)((rx[4] << 8) | rx[5]);
        if (qdcount == 0) continue;

        uint16_t qtype = 0;
        int qend = parse_question_end(rx, len, &qtype);
        if (qend < 0 || qend + 16 > (int)sizeof(tx)) continue;

        memcpy(tx, rx, (size_t)qend);
        /* Response flags: QR=1, AA=1, preserve RD from query, RA=1, RCODE=0 (NOERROR) */
        tx[2] = (uint8_t)(0x84 | (rx[2] & 0x01));
        tx[3] = 0x80;
        tx[4] = 0x00; tx[5] = 0x01; /* QDCOUNT = 1 */
        tx[8] = 0x00; tx[9] = 0x00; /* NSCOUNT = 0 */
        tx[10] = 0x00; tx[11] = 0x00; /* ARCOUNT = 0 */

        int tx_len = qend;
        if (qtype == 1U || qtype == 255U) {
            /* A or ANY query -> return 192.168.4.1 */
            tx[6] = 0x00; tx[7] = 0x01; /* ANCOUNT = 1 */
            static const uint8_t ans[16] = {
                0xC0, 0x0C,
                0x00, 0x01,
                0x00, 0x01,
                0x00, 0x00, 0x00, 0x1E,
                0x00, 0x04,
                192, 168, 4, 1
            };
            memcpy(tx + qend, ans, sizeof(ans));
            tx_len = qend + (int)sizeof(ans);
        } else {
            /* AAAA (28), HTTPS (65), SVCB (64), etc. -> clean RFC 4074 NODATA (NOERROR, ANCOUNT=0)
             * so Android/iOS/Chrome immediately use the IPv4 A record instead of rejecting malformed RR type. */
            tx[6] = 0x00; tx[7] = 0x00; /* ANCOUNT = 0 */
        }

        sendto(sock, tx, (size_t)tx_len, 0,
               (struct sockaddr *)&from, from_len);
    }

    close(sock);
    ESP_LOGI(TAG, "Captive DNS portal stopped");
    s_running = false;
    s_task = NULL;
    vTaskDelete(NULL);
}

void dns_portal_start(void)
{
    if (s_running) return;
    s_stop_req = false;
    s_running = true;
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        dns_task, "bog_dns", 4096, NULL, 3, &s_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ok = xTaskCreatePinnedToCore(dns_task, "bog_dns", 3584, NULL, 3, &s_task, 0);
    }
    if (ok != pdPASS) {
        s_running = false;
        s_task = NULL;
        ESP_LOGE(TAG, "Failed to spawn bog_dns task");
    }
}

void dns_portal_stop(void)
{
    if (!s_running) return;
    s_stop_req = true;
}

bool dns_portal_is_running(void)
{
    return s_running;
}
