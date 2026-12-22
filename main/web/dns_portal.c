#include "web/dns_portal.h"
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

static int parse_question_end(const uint8_t *pkt, int len)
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

        int qend = parse_question_end(rx, len);
        if (qend < 0 || qend + 16 > (int)sizeof(tx)) continue;

        memcpy(tx, rx, (size_t)qend);
        /* Response flags: QR=1, AA=1, RA=1, RCODE=0 */
        tx[2] = 0x85;
        tx[3] = 0x80;
        tx[4] = 0x00; tx[5] = 0x01; /* QDCOUNT = 1 */
        tx[6] = 0x00; tx[7] = 0x01; /* ANCOUNT = 1 */
        tx[8] = 0x00; tx[9] = 0x00; /* NSCOUNT = 0 */
        tx[10] = 0x00; tx[11] = 0x00; /* ARCOUNT = 0 */

        /* Answer RR: pointer to QNAME (0x0C), TYPE A, CLASS IN, TTL 30s, RDLEN 4, 192.168.4.1 */
        static const uint8_t ans[16] = {
            0xC0, 0x0C,
            0x00, 0x01,
            0x00, 0x01,
            0x00, 0x00, 0x00, 0x1E,
            0x00, 0x04,
            192, 168, 4, 1
        };
        memcpy(tx + qend, ans, sizeof(ans));

        sendto(sock, tx, (size_t)(qend + (int)sizeof(ans)), 0,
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
    BaseType_t ok = xTaskCreatePinnedToCore(dns_task, "bog_dns", 3072, NULL, 3, &s_task, 0);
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
