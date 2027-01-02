/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "snmp_client.h"
#include "types.h"
#include "log.h"

#define ASN_INTEGER         0x02
#define ASN_OCTET_STR       0x04
#define ASN_NULL            0x05
#define ASN_OBJECT_ID       0x06
#define ASN_SEQUENCE        0x30
#define ASN_COUNTER32       0x41
#define ASN_GAUGE32         0x42
#define ASN_TIMETICKS       0x43
#define ASN_COUNTER64       0x46
#define ASN_NO_SUCH_OBJECT  0x80
#define ASN_NO_SUCH_INSTANCE 0x81
#define ASN_END_OF_MIB_VIEW 0x82

#define SNMP_GET            0xA0
#define SNMP_GETNEXT        0xA1
#define SNMP_RESPONSE       0xA2
#define SNMP_SET            0xA3

typedef struct {
    const uint8_t *data;
    size_t len;
} BerCursor;

typedef struct {
    int type;
    int32_t reqId;
    const char *community;
    const uint32_t *oid;
    size_t oidLen;
    size_t baseLen;
    const SnmpValue *setValue;
} SnmpRequest;

static size_t ber_put_len(uint8_t *buf, size_t len) {

    if (len < 128) {
        buf[0] = (uint8_t)len;
        return 1;
    }

    if (len < 256) {
        buf[0] = 0x81;
        buf[1] = (uint8_t)len;
        return 2;
    }

    buf[0] = 0x82;
    buf[1] = (uint8_t)((len >> 8) & 0xFF);
    buf[2] = (uint8_t)(len & 0xFF);

    return 3;
}

static int ber_get_len(const uint8_t *buf,
                       size_t bufLen,
                       size_t *len,
                       size_t *used) {

    if (bufLen < 1) {
        return -1;
    }

    if ((buf[0] & 0x80) == 0) {
        *len = buf[0];
        *used = 1;
        return 0;
    }

    if (buf[0] == 0x81 && bufLen >= 2) {
        *len = buf[1];
        *used = 2;
        return 0;
    }

    if (buf[0] == 0x82 && bufLen >= 3) {
        *len = ((size_t)buf[1] << 8) | buf[2];
        *used = 3;
        return 0;
    }

    return -1;
}

/* A child can only consume bytes inside its enclosing BER object. */
static bool ber_take(BerCursor *parent, uint8_t tag, BerCursor *child) {

    size_t len = 0;
    size_t used = 0;

    if (parent->len < 2 || parent->data[0] != tag ||
        ber_get_len(parent->data + 1, parent->len - 1, &len, &used) ||
        len > parent->len - 1 - used) {
        return false;
    }

    child->data = parent->data + 1 + used;
    child->len = len;
    parent->data += 1 + used + len;
    parent->len -= 1 + used + len;
    return true;
}

static int ber_put_tlv(uint8_t type,
                       const uint8_t *val,
                       size_t vlen,
                       uint8_t *out,
                       size_t outLen,
                       size_t *written) {

    size_t lused;

    if (outLen < 1) {
        return -1;
    }

    out[0] = type;
    lused = ber_put_len(out + 1, vlen);

    if (1 + lused + vlen > outLen) {
        return -1;
    }

    if (vlen > 0 && val != NULL) {
        memcpy(out + 1 + lused, val, vlen);
    }

    *written = 1 + lused + vlen;

    return 0;
}

static int ber_encode_int(int64_t value,
                          uint8_t *buf,
                          size_t bufLen,
                          size_t *written) {

    uint8_t tmp[9];
    size_t i;
    int64_t v;
    bool neg;

    i = sizeof(tmp);
    v = value;
    neg = (value < 0);

    do {
        tmp[--i] = (uint8_t)(v & 0xFF);
        v >>= 8;
    } while ((neg && v != -1) || (!neg && v != 0));

    if (!neg && (tmp[i] & 0x80)) {
        tmp[--i] = 0;
    }

    if (neg && !(tmp[i] & 0x80)) {
        tmp[--i] = 0xFF;
    }

    return ber_put_tlv(ASN_INTEGER,
                       tmp + i,
                       sizeof(tmp) - i,
                       buf,
                       bufLen,
                       written);
}

static int ber_decode_int(const uint8_t *buf, size_t len, int64_t *value) {

    size_t i = 0;
    int64_t v = 0;

    if (len == 0 || len > sizeof(int32_t) ||
        (len > 1 && buf[0] == 0 && !(buf[1] & 0x80)) ||
        (len > 1 && buf[0] == 0xff && (buf[1] & 0x80))) {
        return -1;
    }

    v = (buf[0] & 0x80) ? -1 : 0;
    for (i = 0; i < len; i++) {
        v = v * 256 + buf[i];
    }

    *value = v;
    return 0;
}

static bool ber_take_int(BerCursor *parent, int64_t *value) {

    BerCursor field = {0};

    return ber_take(parent, ASN_INTEGER, &field) &&
           ber_decode_int(field.data, field.len, value) == 0;
}

static int ber_decode_uint(const uint8_t *buf, size_t len, size_t width,
                           uint64_t *value) {

    uint64_t v = 0;
    size_t i = 0;

    if (len == 0 || (buf[0] & 0x80)) {
        return -1;
    }

    /* The high half of the unsigned range needs one leading sign byte. */
    if (len > 1 && buf[0] == 0) {
        if (!(buf[1] & 0x80)) {
            return -1;
        }
        i++;
    }

    if (len - i > width) {
        return -1;
    }

    for (; i < len; i++) {
        v = (v << 8) | buf[i];
    }
    *value = v;
    return 0;
}

static int ber_encode_string(uint8_t type,
                             const void *data,
                             size_t len,
                             uint8_t *buf,
                             size_t bufLen,
                             size_t *written) {

    return ber_put_tlv(type,
                       (const uint8_t *)data,
                       len,
                       buf,
                       bufLen,
                       written);
}

static int ber_encode_oid(const uint32_t *oid,
                          size_t oidLen,
                          uint8_t *buf,
                          size_t bufLen,
                          size_t *written) {

    uint8_t tmp[256] = {0};
    uint8_t stack[5] = {0};
    uint64_t v = 0;
    size_t n = 0;
    size_t i = 0;
    size_t depth = 0;

    if (oidLen < 2 || oid[0] > 2 || (oid[0] < 2 && oid[1] > 39)) {
        return -1;
    }

    for (i = 1; i < oidLen; i++) {
        v = oid[i];
        if (i == 1) {
            v += oid[0] * 40;
        }

        depth = 0;
        do {
            stack[depth++] = (uint8_t)(v & 0x7f);
            v >>= 7;
        } while (v > 0);

        if (depth > sizeof(tmp) - n) {
            return -1;
        }
        while (depth > 1) {
            tmp[n++] = stack[--depth] | 0x80;
        }
        tmp[n++] = stack[0];
    }

    return ber_put_tlv(ASN_OBJECT_ID, tmp, n, buf, bufLen, written);
}

static int ber_decode_oid(const uint8_t *buf,
                          size_t len,
                          uint32_t *oid,
                          size_t *oidLen) {

    size_t i = 0;
    size_t n = 0;
    uint64_t v = 0;
    uint32_t first = 0;

    if (len == 0 || *oidLen < 2) {
        return -1;
    }

    while (i < len) {
        if (n == *oidLen || buf[i] == 0x80) {
            return -1;
        }

        v = 0;
        do {
            if (i == len || v > UINT32_MAX) {
                return -1;
            }
            v = (v << 7) | (buf[i++] & 0x7f);
        } while (buf[i - 1] & 0x80);

        if (n == 0) {
            first = v >= 80 ? 2 : (uint32_t)(v / 40);
            oid[n++] = first;
            v -= first * 40;
        }

        if (v > UINT32_MAX) {
            return -1;
        }
        oid[n++] = (uint32_t)v;
    }

    *oidLen = n;
    return 0;
}

static int decode_value(uint8_t type,
                        const uint8_t *buf,
                        size_t len,
                        SnmpValue *out) {

    size_t width = 0;

    switch (type) {
    case ASN_INTEGER:
        out->type = SNMP_VALUE_INT;
        return ber_decode_int(buf, len, &out->intValue);

    case ASN_COUNTER32:
        out->type = SNMP_VALUE_COUNTER32;
        break;

    case ASN_GAUGE32:
        out->type = SNMP_VALUE_GAUGE32;
        break;

    case ASN_TIMETICKS:
        out->type = SNMP_VALUE_UINT;
        break;

    case ASN_COUNTER64:
        out->type = SNMP_VALUE_COUNTER64;
        break;

    case ASN_OCTET_STR:
        if (len >= sizeof(out->stringValue) || memchr(buf, 0, len)) {
            return -1;
        }
        out->type = SNMP_VALUE_STRING;
        memcpy(out->stringValue, buf, len);
        out->stringValue[len] = '\0';
        return 0;

    case ASN_OBJECT_ID:
        out->type = SNMP_VALUE_OID;
        out->oidLen = sizeof(out->oid) / sizeof(out->oid[0]);
        return ber_decode_oid(buf, len, out->oid, &out->oidLen);

    default:
        return -1;
    }

    width = type == ASN_COUNTER64 ? sizeof(uint64_t) : sizeof(uint32_t);
    return ber_decode_uint(buf, len, width, &out->uintValue);
}

static int build_request(int pduType,
                         const char *community,
                         int32_t reqId,
                         const uint32_t *oid,
                         size_t oidLen,
                         const SnmpValue *setVal,
                         uint8_t *out,
                         size_t outLen,
                         size_t *written) {

    uint8_t oidTlv[256];
    uint8_t valTlv[300];
    uint8_t vbContent[600];
    uint8_t vbSeq[700];
    uint8_t vblSeq[800];
    uint8_t pduContent[900];
    uint8_t pdu[1000];
    uint8_t msgContent[1100];
    uint8_t *ptr;
    size_t nOid;
    size_t nVal;
    size_t nVbSeq;
    size_t nVbl;
    size_t nReq;
    size_t nErr;
    size_t nErrIdx;
    size_t nPdu;
    size_t nVer;
    size_t nCom;
    size_t nMsg;

    if (ber_encode_oid(oid,
                       oidLen,
                       oidTlv,
                       sizeof(oidTlv),
                       &nOid) != 0) {
        return -1;
    }

    if (setVal == NULL || setVal->type == SNMP_VALUE_NONE) {
        if (ber_put_tlv(ASN_NULL,
                        NULL,
                        0,
                        valTlv,
                        sizeof(valTlv),
                        &nVal) != 0) {
            return -1;
        }
    } else if (setVal->type == SNMP_VALUE_INT) {
        if (ber_encode_int(setVal->intValue,
                           valTlv,
                           sizeof(valTlv),
                           &nVal) != 0) {
            return -1;
        }
    } else if (setVal->type == SNMP_VALUE_STRING) {
        if (ber_encode_string(ASN_OCTET_STR,
                              setVal->stringValue,
                              strlen(setVal->stringValue),
                              valTlv,
                              sizeof(valTlv),
                              &nVal) != 0) {
            return -1;
        }
    } else {
        return -1;
    }

    ptr = vbContent;
    memcpy(ptr, oidTlv, nOid);
    ptr += nOid;
    memcpy(ptr, valTlv, nVal);
    ptr += nVal;

    if (ber_put_tlv(ASN_SEQUENCE,
                    vbContent,
                    (size_t)(ptr - vbContent),
                    vbSeq,
                    sizeof(vbSeq),
                    &nVbSeq) != 0) {
        return -1;
    }

    if (ber_put_tlv(ASN_SEQUENCE,
                    vbSeq,
                    nVbSeq,
                    vblSeq,
                    sizeof(vblSeq),
                    &nVbl) != 0) {
        return -1;
    }

    ptr = pduContent;

    if (ber_encode_int(reqId, ptr, sizeof(pduContent), &nReq) != 0) {
        return -1;
    }
    ptr += nReq;

    if (ber_encode_int(0,
                       ptr,
                       sizeof(pduContent) - (size_t)(ptr - pduContent),
                       &nErr) != 0) {
        return -1;
    }
    ptr += nErr;

    if (ber_encode_int(0,
                       ptr,
                       sizeof(pduContent) - (size_t)(ptr - pduContent),
                       &nErrIdx) != 0) {
        return -1;
    }
    ptr += nErrIdx;

    memcpy(ptr, vblSeq, nVbl);
    ptr += nVbl;

    if (ber_put_tlv((uint8_t)pduType,
                    pduContent,
                    (size_t)(ptr - pduContent),
                    pdu,
                    sizeof(pdu),
                    &nPdu) != 0) {
        return -1;
    }

    ptr = msgContent;

    if (ber_encode_int(1, ptr, sizeof(msgContent), &nVer) != 0) {
        return -1;
    }
    ptr += nVer;

    if (ber_encode_string(ASN_OCTET_STR,
                          community,
                          strlen(community),
                          ptr,
                          sizeof(msgContent) - (size_t)(ptr - msgContent),
                          &nCom) != 0) {
        return -1;
    }
    ptr += nCom;

    memcpy(ptr, pdu, nPdu);
    ptr += nPdu;

    if (ber_put_tlv(ASN_SEQUENCE,
                    msgContent,
                    (size_t)(ptr - msgContent),
                    out,
                    outLen,
                    &nMsg) != 0) {
        return -1;
    }

    *written = nMsg;

    return 0;
}

static int compare_oid(const uint32_t *a, size_t aLen,
                       const uint32_t *b, size_t bLen) {

    size_t i = 0;

    for (i = 0; i < aLen && i < bLen; i++) {
        if (a[i] != b[i]) {
            return a[i] > b[i] ? 1 : -1;
        }
    }

    return (aLen > bLen) - (aLen < bLen);
}

static int decode_binding(const SnmpRequest *request, BerCursor binding,
                          SnmpVarBind *out) {

    BerCursor name = {0};
    BerCursor field = {0};
    SnmpVarBind vb = {0};
    int order = 0;
    uint8_t type = 0;

    vb.oidLen = sizeof(vb.oid) / sizeof(vb.oid[0]);
    if (!ber_take(&binding, ASN_OBJECT_ID, &name) ||
        ber_decode_oid(name.data, name.len, vb.oid, &vb.oidLen) ||
        !binding.len) {
        return SWITCHD_ERR_PROTOCOL;
    }

    type = binding.data[0];
    if (!ber_take(&binding, type, &field) || binding.len) {
        return SWITCHD_ERR_PROTOCOL;
    }

    order = compare_oid(vb.oid, vb.oidLen, request->oid, request->oidLen);
    if (request->type != SNMP_GETNEXT && order != 0) {
        return SWITCHD_ERR_PROTOCOL;
    }

    if (type == ASN_NO_SUCH_OBJECT || type == ASN_NO_SUCH_INSTANCE) {
        return field.len ? SWITCHD_ERR_PROTOCOL : SWITCHD_ERR_NOTFOUND;
    }

    if (type == ASN_END_OF_MIB_VIEW) {
        if (request->type != SNMP_GETNEXT || field.len || order != 0) {
            return SWITCHD_ERR_PROTOCOL;
        }
        /* Only this exception yields a successful empty GETNEXT. */
        *out = vb;
        return SWITCHD_OK;
    }

    if (request->type == SNMP_GETNEXT && order <= 0) {
        return SWITCHD_ERR_PROTOCOL;
    }

    /* The next column may hold binary data, e.g. a MAC address. Only
     * decode values that belong to the requested subtree. */
    if (request->baseLen &&
        !snmp_oid_has_prefix(vb.oid, vb.oidLen, request->oid,
                             request->baseLen)) {
        *out = vb;
        return SWITCHD_OK;
    }

    if (decode_value(type, field.data, field.len, &vb.value)) {
        return SWITCHD_ERR_PROTOCOL;
    }

    /* A successful SET echoes the requested varbind. It is not readback. */
    if (request->type == SNMP_SET) {
        if (!request->setValue || vb.value.type != request->setValue->type) {
            return SWITCHD_ERR_PROTOCOL;
        }
        if (vb.value.type == SNMP_VALUE_INT) {
            return vb.value.intValue == request->setValue->intValue ?
                   SWITCHD_OK : SWITCHD_ERR_PROTOCOL;
        }
        if (vb.value.type == SNMP_VALUE_STRING &&
            !strcmp(vb.value.stringValue, request->setValue->stringValue)) {
            return SWITCHD_OK;
        }
        return SWITCHD_ERR_PROTOCOL;
    }

    *out = vb;
    return SWITCHD_OK;
}

static int parse_response(const uint8_t *buf, size_t len,
                          const SnmpRequest *request, SnmpVarBind *out) {

    BerCursor packet = {.data = buf, .len = len};
    BerCursor message = {0};
    BerCursor community = {0};
    BerCursor pdu = {0};
    BerCursor list = {0};
    BerCursor binding = {0};
    int64_t version = 0;
    int64_t reqId = 0;
    int64_t status = 0;
    int64_t index = 0;

    if (!ber_take(&packet, ASN_SEQUENCE, &message) || packet.len ||
        !ber_take_int(&message, &version) ||
        !ber_take(&message, ASN_OCTET_STR, &community) ||
        !ber_take(&message, SNMP_RESPONSE, &pdu) || message.len ||
        !ber_take_int(&pdu, &reqId) || reqId != request->reqId ||
        !ber_take_int(&pdu, &status) ||
        !ber_take_int(&pdu, &index)) {
        return SWITCHD_ERR_PROTOCOL;
    }

    if (version != 1 || community.len != strlen(request->community) ||
        memcmp(community.data, request->community, community.len)) {
        return SWITCHD_ERR_PROTOCOL;
    }

    if (status != 0) {
        return SWITCHD_ERR_SNMP;
    }

    if (index != 0 || !ber_take(&pdu, ASN_SEQUENCE, &list) || pdu.len ||
        !ber_take(&list, ASN_SEQUENCE, &binding) || list.len) {
        return SWITCHD_ERR_PROTOCOL;
    }

    return decode_binding(request, binding, out);
}

int snmp_session_init(SnmpSession *s,
                      const char *host,
                      int port,
                      const char *community,
                      int timeoutMs,
                      int retries) {

    if (s == NULL || host == NULL || community == NULL) {
        return SWITCHD_ERR_INVAL;
    }

    memset(s, 0, sizeof(*s));

    snprintf(s->host, sizeof(s->host), "%s", host);
    snprintf(s->community, sizeof(s->community), "%s", community);

    s->port = port;
    s->timeoutMs = timeoutMs;
    s->retries = retries;

    return SWITCHD_OK;
}

static void snmp_oid_debug(const uint32_t *oid,
                           size_t oidLen,
                           char *buf,
                           size_t bufLen) {

    size_t i;
    size_t off;

    if (!buf || bufLen == 0) {
        return;
    }

    off = 0;
    buf[0] = '\0';

    for (i = 0; i < oidLen && off < bufLen; i++) {
        off += (size_t)snprintf(buf + off,
                                (off < bufLen) ? bufLen - off : 0,
                                "%s%u",
                                (i == 0) ? "" : ".",
                                oid[i]);
    }
}

static int64_t monotonic_ms(void) {

    struct timespec now = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }

    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int limit_timeout(int64_t deadlineMs, int *timeoutMs) {

    int64_t nowMs = 0;

    if (!deadlineMs) {
        return SWITCHD_OK;
    }

    nowMs = monotonic_ms();
    if (nowMs < 0) {
        return SWITCHD_ERR_IO;
    }

    if (nowMs >= deadlineMs) {
        return SWITCHD_ERR_TIMEOUT;
    }

    if (deadlineMs - nowMs < *timeoutMs) {
        *timeoutMs = (int)(deadlineMs - nowMs);
    }

    return SWITCHD_OK;
}

static int snmp_request(SnmpSession *s,
                        int pduType,
                        const uint32_t *oid,
                        size_t oidLen,
                        const SnmpValue *setVal,
                        SnmpVarBind *out,
                        size_t baseLen,
                        int64_t deadlineMs) {

    struct sockaddr_in addr = {0};
    struct sockaddr_in peer = {0};
    socklen_t peerLen = sizeof(peer);
    SnmpRequest request = {0};
    uint8_t req[1200] = {0};
    uint8_t resp[1500] = {0};
    fd_set rfds = {0};
    struct timeval tv = {0};
    char oidStr[256] = {0};
    size_t reqLen = 0;
    ssize_t n = 0;
    int sockFd = -1;
    int attempt = 0;
    int retries = 0;
    int timeoutMs = 0;
    int ret = SWITCHD_OK;

    if (!s || !oid || oidLen < 2 ||
        oidLen > sizeof(out->oid) / sizeof(out->oid[0]) ||
        (pduType != SNMP_SET && !out)) {
        return SWITCHD_ERR_INVAL;
    }

    snmp_oid_debug(oid, oidLen, oidStr, sizeof(oidStr));

    request.type = pduType;
    request.reqId = (int32_t)(time(NULL) ^ getpid() ^ rand());
    request.community = s->community;
    request.oid = oid;
    request.oidLen = oidLen;
    request.baseLen = baseLen;
    request.setValue = setVal;

    if (build_request(pduType,
                      s->community,
                      request.reqId,
                      oid,
                      oidLen,
                      setVal,
                      req,
                      sizeof(req),
                      &reqLen) != 0) {
        log_error("snmp: build request failed pdu=%d oid=%s",
                  pduType,
                  oidStr);
        return SWITCHD_ERR_PROTOCOL;
    }

    sockFd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockFd < 0) {
        log_error("snmp: socket failed host=%s port=%d errno=%d",
                  s->host,
                  s->port,
                  errno);
        return SWITCHD_ERR_IO;
    }

    if (sockFd >= FD_SETSIZE) {
        close(sockFd);
        return SWITCHD_ERR_IO;
    }

    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)s->port);

    if (inet_pton(AF_INET, s->host, &addr.sin_addr) != 1) {
        log_error("snmp: invalid host '%s'", s->host);
        close(sockFd);
        return SWITCHD_ERR_INVAL;
    }

    /* A lost reply does not tell us whether a SET took effect. */
    retries = pduType == SNMP_SET ? 0 : s->retries;
    for (attempt = 0; attempt <= retries; attempt++) {
        timeoutMs = s->timeoutMs > 0 ? s->timeoutMs : 500;
        ret = limit_timeout(deadlineMs, &timeoutMs);
        if (ret != SWITCHD_OK) {
            close(sockFd);
            return ret;
        }

        if (sendto(sockFd,
                   req,
                   reqLen,
                   deadlineMs ? MSG_DONTWAIT : 0,
                   (struct sockaddr *)&addr,
                   sizeof(addr)) < 0) {
            log_error("snmp: sendto failed host=%s port=%d oid=%s errno=%d",
                      s->host,
                      s->port,
                      oidStr,
                      errno);
            close(sockFd);
            return SWITCHD_ERR_IO;
        }

        FD_ZERO(&rfds);
        FD_SET(sockFd, &rfds);

        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;

        n = select(sockFd + 1, &rfds, NULL, NULL, &tv);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }

            log_error("snmp: select failed host=%s port=%d oid=%s errno=%d",
                      s->host,
                      s->port,
                      oidStr,
                      errno);
            close(sockFd);
            return SWITCHD_ERR_IO;
        }

        if (n == 0) {
            log_error("snmp: timeout host=%s port=%d oid=%s attempt=%d/%d",
                      s->host,
                      s->port,
                      oidStr,
                      attempt + 1,
                      retries + 1);
            continue;
        }

        peerLen = sizeof(peer);
        n = recvfrom(sockFd, resp, sizeof(resp), MSG_TRUNC | MSG_DONTWAIT,
                     (struct sockaddr *)&peer, &peerLen);
        if (n < 0) {
            log_error("snmp: recv failed host=%s port=%d oid=%s errno=%d",
                      s->host,
                      s->port,
                      oidStr,
                      errno);
            close(sockFd);
            return SWITCHD_ERR_IO;
        }

        close(sockFd);
        ret = limit_timeout(deadlineMs, &timeoutMs);
        if (ret != SWITCHD_OK) {
            return ret;
        }

        if ((size_t)n > sizeof(resp) || peerLen != sizeof(peer) ||
            peer.sin_family != AF_INET ||
            peer.sin_addr.s_addr != addr.sin_addr.s_addr ||
            peer.sin_port != addr.sin_port) {
            return SWITCHD_ERR_PROTOCOL;
        }

        ret = parse_response(resp, (size_t)n, &request, out);
        if (ret == SWITCHD_OK) {
            log_debug("snmp: ok pdu=%d oid=%s bytes=%zd",
                      pduType,
                      oidStr,
                      n);
            return SWITCHD_OK;
        }

        log_error("snmp: invalid response pdu=%d oid=%s bytes=%zd err=%d",
                  pduType,
                  oidStr,
                  n,
                  ret);
        return ret;
    }

    close(sockFd);

    return SWITCHD_ERR_TIMEOUT;
}

int snmp_get(SnmpSession *s,
             const uint32_t *oid,
             size_t oidLen,
             SnmpVarBind *out) {

    return snmp_request(s, SNMP_GET, oid, oidLen, NULL, out, 0, 0);
}

int snmp_get_next(SnmpSession *s,
                  const uint32_t *oid,
                  size_t oidLen,
                  SnmpVarBind *out) {

    int ret = SWITCHD_OK;

    ret = snmp_request(s, SNMP_GETNEXT, oid, oidLen, NULL, out, 0, 0);
    if (ret == SWITCHD_OK && out->value.type == SNMP_VALUE_NONE) {
        return SWITCHD_ERR_NOTFOUND;
    }
    return ret;
}

int snmp_set_integer(SnmpSession *s,
                     const uint32_t *oid,
                     size_t oidLen,
                     int32_t value) {

    SnmpValue v;

    memset(&v, 0, sizeof(v));

    v.type = SNMP_VALUE_INT;
    v.intValue = value;

    return snmp_request(s, SNMP_SET, oid, oidLen, &v, NULL, 0, 0);
}

int snmp_set_string(SnmpSession *s,
                    const uint32_t *oid,
                    size_t oidLen,
                    const char *value) {

    SnmpValue v;

    memset(&v, 0, sizeof(v));

    v.type = SNMP_VALUE_STRING;
    snprintf(v.stringValue, sizeof(v.stringValue), "%s", value);

    return snmp_request(s, SNMP_SET, oid, oidLen, &v, NULL, 0, 0);
}

int snmp_walk(SnmpSession *s,
              const uint32_t *baseOid,
              size_t baseLen,
              int (*cb)(const SnmpVarBind *vb, void *arg),
              void *arg) {

    SnmpVarBind vb = {0};
    uint32_t cur[64] = {0};
    size_t curLen = baseLen;
    size_t rows = 0;
    int64_t startMs = 0;
    int64_t deadlineMs = 0;
    int ret = SWITCHD_OK;

    if (!s || !baseOid || !cb || baseLen < 2 ||
        baseLen > sizeof(cur) / sizeof(cur[0])) {
        return SWITCHD_ERR_INVAL;
    }

    startMs = monotonic_ms();
    if (startMs < 0) {
        return SWITCHD_ERR_IO;
    }
    deadlineMs = startMs + SNMP_WALK_TIMEOUT_MS;
    memcpy(cur, baseOid, baseLen * sizeof(cur[0]));

    for (;;) {
        ret = snmp_request(s, SNMP_GETNEXT, cur, curLen, NULL, &vb,
                           baseLen, deadlineMs);
        if (ret != SWITCHD_OK) {
            return ret;
        }

        if (vb.value.type == SNMP_VALUE_NONE) {
            return SWITCHD_OK;
        }

        /* Allow one final GETNEXT to establish clean completion. */
        if (rows >= SNMP_WALK_MAX_ROWS) {
            return SWITCHD_ERR_PROTOCOL;
        }

        ret = cb(&vb, arg);
        if (ret != SWITCHD_OK) {
            return ret;
        }

        rows++;
        memcpy(cur, vb.oid, vb.oidLen * sizeof(cur[0]));
        curLen = vb.oidLen;
    }
}

int snmp_oid_from_string(const char *s, uint32_t *oid, size_t *oidLen) {

    char tmp[256];
    char *tok;
    char *save;
    size_t n;

    n = 0;

    if (s == NULL || oid == NULL || oidLen == NULL) {
        return -1;
    }

    snprintf(tmp, sizeof(tmp), "%s", s);

    tok = strtok_r(tmp, ".", &save);
    while (tok != NULL) {
        if (n >= *oidLen) {
            return -1;
        }

        oid[n++] = (uint32_t)strtoul(tok, NULL, 10);
        tok = strtok_r(NULL, ".", &save);
    }

    *oidLen = n;

    return 0;
}

int snmp_oid_has_prefix(const uint32_t *oid,
                        size_t oidLen,
                        const uint32_t *prefix,
                        size_t prefixLen) {

    size_t i;

    if (oidLen < prefixLen) {
        return 0;
    }

    for (i = 0; i < prefixLen; i++) {
        if (oid[i] != prefix[i]) {
            return 0;
        }
    }

    return 1;
}

char *snmp_oid_to_string(const uint32_t *oid,
                         size_t oidLen,
                         char *buf,
                         size_t bufLen) {

    size_t i;
    size_t off;

    off = 0;

    if (buf == NULL || bufLen == 0) {
        return buf;
    }

    buf[0] = '\0';

    for (i = 0; i < oidLen; i++) {
        off += (size_t)snprintf(buf + off,
                                (off < bufLen) ? bufLen - off : 0,
                                "%s%u",
                                (i == 0) ? "" : ".",
                                oid[i]);

        if (off >= bufLen) {
            break;
        }
    }

    return buf;
}
