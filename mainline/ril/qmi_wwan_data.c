// SPDX-License-Identifier: Apache-2.0
/*
 * Minimal QMI WDA/WDS data session controller over Linux QRTR for msm8916 wwan0
 */

#include "qmi_wwan_data.h"

#include <arpa/inet.h>
#include <endian.h>
#include <errno.h>
#include <libqrtr.h>
#include <linux/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define LOG_TAG "RIL-QMI"
#include <log/log.h>

#define QMI_SERVICE_WDS 0x01
#define QMI_SERVICE_WDA 0x1A

#define QMI_TYPE_REQUEST  0x00
#define QMI_TYPE_RESPONSE 0x02

/* WDA messages & TLVs */
#define QMI_WDA_SET_DATA_FORMAT 0x0020
#define TLV_WDA_LINK_PROT       0x11
#define WDA_LINK_PROT_RAW_IP    2

/* WDS messages & TLVs */
#define QMI_WDS_START_NETWORK_INTERFACE   0x0020
#define QMI_WDS_STOP_NETWORK_INTERFACE    0x0021
#define QMI_WDS_GET_CURRENT_SETTINGS      0x002D
#define QMI_WDS_SET_CLIENT_IP_FAMILY_PREF 0x004D

#define TLV_RESULT_CODE         0x02
#define TLV_WDS_PKT_HANDLE      0x01
#define TLV_WDS_IP_PREF_SET     0x01
#define TLV_WDS_REQ_SETTINGS    0x10
#define TLV_WDS_APN             0x14
#define TLV_WDS_PRIM_DNS_V4     0x15
#define TLV_WDS_SEC_DNS_V4      0x16
#define TLV_WDS_IP_FAMILY_PREF  0x19
#define TLV_WDS_IPV4_ADDR       0x1E
#define TLV_WDS_IPV4_GW         0x20
#define TLV_WDS_IPV4_MASK       0x21
#define TLV_WDS_IPV6_ADDR       0x25
#define TLV_WDS_IPV6_GW         0x26
#define TLV_WDS_PRIM_DNS_V6     0x27
#define TLV_WDS_SEC_DNS_V6      0x28
#define TLV_WDS_MTU             0x29

struct qmi_hdr {
    uint8_t type;
    uint16_t txn_id;
    uint16_t msg_id;
    uint16_t msg_len;
} __attribute__((packed));

struct qmi_tlv_hdr {
    uint8_t type;
    uint16_t len;
} __attribute__((packed));

static pthread_mutex_t g_qmi_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_v4_sock = -1;
static int g_v6_sock = -1;
static uint32_t g_v4_handle = 0;
static uint32_t g_v6_handle = 0;
static uint16_t g_txn = 1;
static struct qmi_data_session g_session = {
    .active = false,
    .ifname = "wwan0",
    .type = "IP",
    .mtu = 1420,
};

static size_t append_tlv(uint8_t *buf, uint8_t type, uint16_t len, const void *val) {
    struct qmi_tlv_hdr *tlv = (struct qmi_tlv_hdr *)buf;
    tlv->type = type;
    tlv->len = htole16(len);
    if (len > 0 && val != NULL) {
        memcpy(buf + sizeof(*tlv), val, len);
    }
    return sizeof(*tlv) + len;
}

static size_t append_tlv_u8(uint8_t *buf, uint8_t type, uint8_t v) {
    return append_tlv(buf, type, sizeof(v), &v);
}

static size_t append_tlv_u32(uint8_t *buf, uint8_t type, uint32_t v) {
    uint32_t le = htole32(v);
    return append_tlv(buf, type, sizeof(le), &le);
}

static int find_tlv(const uint8_t *payload, size_t len, uint8_t target, const uint8_t **out_val,
                    uint16_t *out_len) {
    size_t off = 0;
    while (off + sizeof(struct qmi_tlv_hdr) <= len) {
        const struct qmi_tlv_hdr *tlv = (const struct qmi_tlv_hdr *)(payload + off);
        uint16_t tlv_len = le16toh(tlv->len);
        off += sizeof(*tlv);
        if (off + tlv_len > len) {
            break;
        }
        if (tlv->type == target) {
            *out_val = payload + off;
            *out_len = tlv_len;
            return 0;
        }
        off += tlv_len;
    }
    return -ENOENT;
}

static int connect_qrtr_service(uint32_t service, uint32_t *out_node, uint32_t *out_port) {
    int sock = qrtr_open(0);
    if (sock < 0) {
        RLOGE("qrtr_open failed: %s", strerror(errno));
        return -1;
    }

    if (qrtr_new_lookup(sock, service, 0, 0) < 0) {
        RLOGE("qrtr_new_lookup(0x%x) failed: %s", service, strerror(errno));
        qrtr_close(sock);
        return -1;
    }

    for (int attempt = 0; attempt < 20; ++attempt) {
        if (qrtr_poll(sock, 250) <= 0) {
            continue;
        }
        uint8_t buf[2048];
        uint32_t src_node = 0, src_port = 0;
        int len = qrtr_recvfrom(sock, buf, sizeof(buf), &src_node, &src_port);
        if (len <= 0) {
            continue;
        }
        struct qrtr_packet pkt;
        if (qrtr_decode(&pkt, buf, (size_t)len, NULL) < 0) {
            continue;
        }
        if (pkt.type == QRTR_TYPE_NEW_SERVER && pkt.service == service && pkt.port != 0) {
            *out_node = pkt.node;
            *out_port = pkt.port;
            return sock;
        }
    }

    RLOGW("Timed out looking up QRTR service 0x%x", service);
    qrtr_close(sock);
    return -1;
}

static int qmi_transact(int sock, uint32_t node, uint32_t port, uint16_t msg_id,
                        const uint8_t *req_tlvs, size_t req_len,
                        uint8_t *resp_tlvs, size_t resp_cap, size_t *out_resp_len) {
    uint8_t tx_buf[1024];
    if (sizeof(struct qmi_hdr) + req_len > sizeof(tx_buf)) {
        return -EMSGSIZE;
    }

    uint16_t txn = g_txn++;
    if (g_txn == 0) {
        g_txn = 1;
    }

    struct qmi_hdr *hdr = (struct qmi_hdr *)tx_buf;
    hdr->type = QMI_TYPE_REQUEST;
    hdr->txn_id = htole16(txn);
    hdr->msg_id = htole16(msg_id);
    hdr->msg_len = htole16((uint16_t)req_len);
    if (req_len > 0 && req_tlvs != NULL) {
        memcpy(tx_buf + sizeof(*hdr), req_tlvs, req_len);
    }

    if (qrtr_sendto(sock, node, port, tx_buf, (unsigned int)(sizeof(*hdr) + req_len)) < 0) {
        RLOGE("qrtr_sendto(msg=0x%04x) failed: %s", msg_id, strerror(errno));
        return -errno;
    }

    for (int attempt = 0; attempt < 25; ++attempt) {
        if (qrtr_poll(sock, 250) <= 0) {
            continue;
        }
        uint8_t rx_buf[2048];
        uint32_t src_node = 0, src_port = 0;
        int rlen = qrtr_recvfrom(sock, rx_buf, sizeof(rx_buf), &src_node, &src_port);
        if (rlen <= 0) {
            continue;
        }
        struct qrtr_packet pkt;
        if (qrtr_decode(&pkt, rx_buf, (size_t)rlen, NULL) < 0) {
            continue;
        }
        if (pkt.type != QRTR_TYPE_DATA || pkt.data_len < sizeof(struct qmi_hdr)) {
            continue;
        }
        const struct qmi_hdr *rh = (const struct qmi_hdr *)pkt.data;
        if (rh->type != QMI_TYPE_RESPONSE || le16toh(rh->txn_id) != txn ||
            le16toh(rh->msg_id) != msg_id) {
            continue;
        }
        uint16_t plen = le16toh(rh->msg_len);
        if (sizeof(*rh) + plen > pkt.data_len || plen > resp_cap) {
            return -EMSGSIZE;
        }
        const uint8_t *payload = (const uint8_t *)pkt.data + sizeof(*rh);
        const uint8_t *res_val = NULL;
        uint16_t res_len = 0;
        if (find_tlv(payload, plen, TLV_RESULT_CODE, &res_val, &res_len) == 0 && res_len >= 4) {
            uint16_t result = le16toh(*(const uint16_t *)res_val);
            uint16_t qerr = le16toh(*(const uint16_t *)(res_val + 2));
            if (result != 0) {
                RLOGW("QMI msg=0x%04x error result=%u code=0x%04x", msg_id, result, qerr);
                return -EPROTO;
            }
        }
        memcpy(resp_tlvs, payload, plen);
        if (out_resp_len) {
            *out_resp_len = plen;
        }
        return 0;
    }

    RLOGE("QMI transaction timeout msg=0x%04x", msg_id);
    return -ETIMEDOUT;
}

static void configure_wda_raw_ip(void) {
    uint32_t node = 0, port = 0;
    int sock = connect_qrtr_service(QMI_SERVICE_WDA, &node, &port);
    if (sock < 0) {
        return;
    }
    uint8_t req[32];
    size_t rlen = append_tlv_u32(req, TLV_WDA_LINK_PROT, WDA_LINK_PROT_RAW_IP);
    uint8_t resp[256];
    size_t plen = 0;
    if (qmi_transact(sock, node, port, QMI_WDA_SET_DATA_FORMAT, req, rlen,
                     resp, sizeof(resp), &plen) == 0) {
        RLOGI("Configured WDA raw-IP data format");
    }
    qrtr_close(sock);
}

static int netdev_set_flags(const char *ifname, bool up, int mtu) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -errno;
    }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));

    if (mtu > 0) {
        ifr.ifr_mtu = mtu;
        if (ioctl(fd, SIOCSIFMTU, &ifr) < 0) {
            RLOGW("SIOCSIFMTU(%s, %d) failed: %s", ifname, mtu, strerror(errno));
        }
    }

    memset(&ifr, 0, sizeof(ifr));
    strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
        if (up) {
            ifr.ifr_flags |= IFF_UP;
        } else {
            ifr.ifr_flags &= ~IFF_UP;
        }
        if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0) {
            RLOGE("SIOCSIFFLAGS(%s) failed: %s", ifname, strerror(errno));
            close(fd);
            return -errno;
        }
    } else {
        RLOGE("SIOCGIFFLAGS(%s) failed: %s", ifname, strerror(errno));
        close(fd);
        return -errno;
    }
    close(fd);
    return 0;
}

static void netdev_set_ipv4(const char *ifname, uint32_t addr_net, uint32_t mask_net) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
    struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = addr_net;
    if (ioctl(fd, SIOCSIFADDR, &ifr) < 0) {
        RLOGW("SIOCSIFADDR failed: %s", strerror(errno));
    }

    if (mask_net != 0) {
        sin->sin_addr.s_addr = mask_net;
        if (ioctl(fd, SIOCSIFNETMASK, &ifr) < 0) {
            RLOGW("SIOCSIFNETMASK failed: %s", strerror(errno));
        }
    }
    close(fd);
}

static int ipv4_mask_to_prefix(uint32_t mask_host) {
    if (mask_host == 0) {
        return 32;
    }
    int prefix = 0;
    for (int i = 31; i >= 0; --i) {
        if (mask_host & (1U << i)) {
            prefix++;
        } else {
            break;
        }
    }
    return prefix;
}

static void format_ipv4_be(uint32_t net_ip, char *buf, size_t sz) {
    struct in_addr addr = {.s_addr = net_ip};
    inet_ntop(AF_INET, &addr, buf, (socklen_t)sz);
}

static void append_token(char *dst, size_t dst_sz, const char *tok) {
    if (!tok || !tok[0]) {
        return;
    }
    if (dst[0] != '\0') {
        strlcat(dst, " ", dst_sz);
    }
    strlcat(dst, tok, dst_sz);
}

static int start_wds_family(uint8_t ip_family, const char *apn, int *out_sock, uint32_t *out_handle,
                            struct qmi_data_session *sess) {
    uint32_t node = 0, port = 0;
    int sock = connect_qrtr_service(QMI_SERVICE_WDS, &node, &port);
    if (sock < 0) {
        return -1;
    }

    uint8_t req[256];
    uint8_t resp[1024];
    size_t rlen = 0, plen = 0;

    rlen = append_tlv_u8(req, TLV_WDS_IP_PREF_SET, ip_family);
    qmi_transact(sock, node, port, QMI_WDS_SET_CLIENT_IP_FAMILY_PREF, req, rlen,
                 resp, sizeof(resp), &plen);

    rlen = 0;
    if (apn && apn[0]) {
        size_t alen = strlen(apn);
        if (alen > 150) {
            alen = 150;
        }
        rlen += append_tlv(req + rlen, TLV_WDS_APN, (uint16_t)alen, apn);
    }
    rlen += append_tlv_u8(req + rlen, TLV_WDS_IP_FAMILY_PREF, ip_family);

    if (qmi_transact(sock, node, port, QMI_WDS_START_NETWORK_INTERFACE, req, rlen,
                     resp, sizeof(resp), &plen) < 0) {
        qrtr_close(sock);
        return -1;
    }

    const uint8_t *val = NULL;
    uint16_t vlen = 0;
    if (find_tlv(resp, plen, TLV_WDS_PKT_HANDLE, &val, &vlen) == 0 && vlen >= 4) {
        *out_handle = le32toh(*(const uint32_t *)val);
    }

    rlen = append_tlv_u32(req, TLV_WDS_REQ_SETTINGS, 0x00003FF3U);
    if (qmi_transact(sock, node, port, QMI_WDS_GET_CURRENT_SETTINGS, req, rlen,
                     resp, sizeof(resp), &plen) == 0) {
        if (find_tlv(resp, plen, TLV_WDS_MTU, &val, &vlen) == 0 && vlen >= 4) {
            int mtu = (int)le32toh(*(const uint32_t *)val);
            if (mtu > 576 && mtu <= 2000) {
                sess->mtu = mtu;
            }
        }
        if (ip_family == 4) {
            uint32_t ip_h = 0, mask_h = 0;
            if (find_tlv(resp, plen, TLV_WDS_IPV4_ADDR, &val, &vlen) == 0 && vlen >= 4) {
                ip_h = le32toh(*(const uint32_t *)val);
                if (find_tlv(resp, plen, TLV_WDS_IPV4_MASK, &val, &vlen) == 0 && vlen >= 4) {
                    mask_h = le32toh(*(const uint32_t *)val);
                }
                char ip_s[INET_ADDRSTRLEN], cidr[48];
                format_ipv4_be(htonl(ip_h), ip_s, sizeof(ip_s));
                snprintf(cidr, sizeof(cidr), "%s/%d", ip_s, ipv4_mask_to_prefix(mask_h));
                append_token(sess->addresses, sizeof(sess->addresses), cidr);
                netdev_set_ipv4(sess->ifname, htonl(ip_h), mask_h ? htonl(mask_h) : 0);
            }
            if (find_tlv(resp, plen, TLV_WDS_IPV4_GW, &val, &vlen) == 0 && vlen >= 4) {
                char gw_s[INET_ADDRSTRLEN];
                format_ipv4_be(htonl(le32toh(*(const uint32_t *)val)), gw_s, sizeof(gw_s));
                append_token(sess->gateways, sizeof(sess->gateways), gw_s);
            }
            if (find_tlv(resp, plen, TLV_WDS_PRIM_DNS_V4, &val, &vlen) == 0 && vlen >= 4) {
                char d_s[INET_ADDRSTRLEN];
                format_ipv4_be(htonl(le32toh(*(const uint32_t *)val)), d_s, sizeof(d_s));
                append_token(sess->dnses, sizeof(sess->dnses), d_s);
            }
            if (find_tlv(resp, plen, TLV_WDS_SEC_DNS_V4, &val, &vlen) == 0 && vlen >= 4) {
                char d_s[INET_ADDRSTRLEN];
                format_ipv4_be(htonl(le32toh(*(const uint32_t *)val)), d_s, sizeof(d_s));
                append_token(sess->dnses, sizeof(sess->dnses), d_s);
            }
        } else if (ip_family == 6) {
            if (find_tlv(resp, plen, TLV_WDS_IPV6_ADDR, &val, &vlen) == 0 && vlen >= 17) {
                char ip6[INET6_ADDRSTRLEN], cidr6[64];
                inet_ntop(AF_INET6, val, ip6, sizeof(ip6));
                snprintf(cidr6, sizeof(cidr6), "%s/%u", ip6, val[16]);
                append_token(sess->addresses, sizeof(sess->addresses), cidr6);
            }
            if (find_tlv(resp, plen, TLV_WDS_IPV6_GW, &val, &vlen) == 0 && vlen >= 16) {
                char gw6[INET6_ADDRSTRLEN];
                inet_ntop(AF_INET6, val, gw6, sizeof(gw6));
                append_token(sess->gateways, sizeof(sess->gateways), gw6);
            }
            if (find_tlv(resp, plen, TLV_WDS_PRIM_DNS_V6, &val, &vlen) == 0 && vlen >= 16) {
                char d6[INET6_ADDRSTRLEN];
                inet_ntop(AF_INET6, val, d6, sizeof(d6));
                append_token(sess->dnses, sizeof(sess->dnses), d6);
            }
            if (find_tlv(resp, plen, TLV_WDS_SEC_DNS_V6, &val, &vlen) == 0 && vlen >= 16) {
                char d6[INET6_ADDRSTRLEN];
                inet_ntop(AF_INET6, val, d6, sizeof(d6));
                append_token(sess->dnses, sizeof(sess->dnses), d6);
            }
        }
    }

    *out_sock = sock;
    return 0;
}

static void stop_wds_socket(int *sock, uint32_t *handle) {
    if (*sock < 0) {
        return;
    }
    if (*handle != 0) {
        uint32_t node = 0, port = 0;
        int tmp = connect_qrtr_service(QMI_SERVICE_WDS, &node, &port);
        if (tmp >= 0) {
            uint8_t req[16], resp[64];
            size_t rlen = append_tlv_u32(req, TLV_WDS_PKT_HANDLE, *handle);
            size_t plen = 0;
            qmi_transact(tmp, node, port, QMI_WDS_STOP_NETWORK_INTERFACE, req, rlen,
                         resp, sizeof(resp), &plen);
            qrtr_close(tmp);
        }
        *handle = 0;
    }
    qrtr_close(*sock);
    *sock = -1;
}

int qmi_data_teardown(void) {
    pthread_mutex_lock(&g_qmi_lock);
    stop_wds_socket(&g_v4_sock, &g_v4_handle);
    stop_wds_socket(&g_v6_sock, &g_v6_handle);
    netdev_set_flags("wwan0", false, 0);
    memset(&g_session, 0, sizeof(g_session));
    strlcpy(g_session.ifname, "wwan0", sizeof(g_session.ifname));
    pthread_mutex_unlock(&g_qmi_lock);
    return 0;
}

int qmi_data_setup(const char *apn, const char *pdp_type, struct qmi_data_session *out) {
    pthread_mutex_lock(&g_qmi_lock);
    stop_wds_socket(&g_v4_sock, &g_v4_handle);
    stop_wds_socket(&g_v6_sock, &g_v6_handle);

    struct qmi_data_session sess;
    memset(&sess, 0, sizeof(sess));
    strlcpy(sess.ifname, "wwan0", sizeof(sess.ifname));
    strlcpy(sess.type, pdp_type ? pdp_type : "IP", sizeof(sess.type));
    sess.mtu = 1420;

    configure_wda_raw_ip();

    bool want_v4 = !pdp_type || strcmp(pdp_type, "IPV6") != 0;
    bool want_v6 = pdp_type && (strcmp(pdp_type, "IPV6") == 0 || strcmp(pdp_type, "IPV4V6") == 0);
    bool ok_v4 = false, ok_v6 = false;

    if (want_v4) {
        ok_v4 = (start_wds_family(4, apn, &g_v4_sock, &g_v4_handle, &sess) == 0);
    }
    if (want_v6) {
        ok_v6 = (start_wds_family(6, apn, &g_v6_sock, &g_v6_handle, &sess) == 0);
    }

    if (!ok_v4 && !ok_v6) {
        pthread_mutex_unlock(&g_qmi_lock);
        return -1;
    }

    if (ok_v4 && !ok_v6) {
        strlcpy(sess.type, "IP", sizeof(sess.type));
    } else if (!ok_v4 && ok_v6) {
        strlcpy(sess.type, "IPV6", sizeof(sess.type));
    } else {
        strlcpy(sess.type, "IPV4V6", sizeof(sess.type));
    }

    if (!sess.dnses[0]) {
        strlcpy(sess.dnses, "8.8.8.8 8.8.4.4", sizeof(sess.dnses));
    }

    netdev_set_flags(sess.ifname, true, sess.mtu);
    sess.active = true;
    g_session = sess;
    if (out) {
        *out = sess;
    }
    RLOGI("QMI data session active: if=%s type=%s addr=%s gw=%s dns=%s mtu=%d",
          sess.ifname, sess.type, sess.addresses, sess.gateways, sess.dnses, sess.mtu);
    pthread_mutex_unlock(&g_qmi_lock);
    return 0;
}

void qmi_data_get_session(struct qmi_data_session *out) {
    pthread_mutex_lock(&g_qmi_lock);
    if (out) {
        *out = g_session;
    }
    pthread_mutex_unlock(&g_qmi_lock);
}
