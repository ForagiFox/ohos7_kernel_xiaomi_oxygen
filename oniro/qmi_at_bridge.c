/*
 * Minimal QMI-over-QRTR to AT PTY bridge for OpenHarmony / Oniro 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * Bridges standard AT commands issued by OHOS libril_vendor.z.so (/dev/ttyUSB0)
 * directly to the real MSM8953 modem's QMI services over AF_QIPCRTR:
 *   - DMS   (service 2): IMEI, IMEISV, MEID, MFR, Model, Baseband Rev
 *   - NAS   (service 3): Signal Strength (CSQ/HCSQ), Serving System (CREG/COPS)
 *   - UIM   (service 11): Card Status (SIM presence)
 *   - VOICE (service 9): Dial (ATD;), Answer (ATA), Hangup (ATH/CHLD), List (CLCC)
 *   - WMS   (service 5): Raw GW-PP PDU SMS send (AT+CMGS=<len> -> > <hex>^Z)
 *   - WDS   (service 1): Start/Stop Data (AT+CGDCONT, AT^NDISDUP, AT^DHCP?, AT+CGACT?)
 *
 * Cross-compile (static, zero external libs):
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -o qmi_at_bridge qmi_at_bridge.c
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define QMI_SVC_WDS   1
#define QMI_SVC_DMS   2
#define QMI_SVC_NAS   3
#define QMI_SVC_WMS   5
#define QMI_SVC_VOICE 9
#define QMI_SVC_UIM   11

/* DMS */
#define QMI_DMS_GET_MFR            0x0021
#define QMI_DMS_GET_MODEL          0x0022
#define QMI_DMS_GET_REV            0x0023
#define QMI_DMS_GET_SERIAL_NUMBERS 0x0025
#define QMI_DMS_GET_OP_MODE        0x002d
#define QMI_DMS_SET_OP_MODE        0x002e

/* NAS */
#define QMI_NAS_GET_SIGNAL_STRENGTH 0x0020
#define QMI_NAS_GET_SERVING_SYSTEM  0x0024

/* UIM */
#define QMI_UIM_READ_TRANSPARENT    0x0020
#define QMI_UIM_GET_CARD_STATUS     0x002f
#define QMI_UIM_CHANGE_PROV_SESSION 0x0038

/* VOICE */
#define QMI_VOICE_DIAL_CALL         0x0020
#define QMI_VOICE_END_CALL          0x0021
#define QMI_VOICE_ANSWER_CALL       0x0022
#define QMI_VOICE_GET_ALL_CALL_INFO 0x002f

/* WMS */
#define QMI_WMS_RAW_SEND 0x0020

/* WDS */
#define QMI_WDS_START_NETWORK_IF 0x0020
#define QMI_WDS_STOP_NETWORK_IF  0x0021
#define QMI_WDS_GET_CUR_SETTINGS 0x002d

#define PTY_LINK_PATH "/dev/ttyUSB0"

static volatile sig_atomic_t g_running = 1;
static uint16_t g_txn = 1;

static void on_sig(int sig)
{
	(void)sig;
	g_running = 0;
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
	p[2] = (v >> 16) & 0xff;
	p[3] = (v >> 24) & 0xff;
}

static size_t tlv_append(uint8_t *buf, size_t off, size_t cap,
			 uint8_t type, const void *val, uint16_t len)
{
	if (off + 3 + len > cap)
		return off;
	buf[off++] = type;
	put_le16(buf + off, len);
	off += 2;
	if (len > 0 && val)
		memcpy(buf + off, val, len);
	return off + len;
}

static int qrtr_lookup_svc(uint32_t service, struct sockaddr_qrtr *out)
{
	int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_qrtr addr = {
		.sq_family = AF_QIPCRTR,
		.sq_node = 1,
		.sq_port = QRTR_PORT_CTRL,
	};
	struct qrtr_ctrl_pkt pkt;
	memset(&pkt, 0, sizeof(pkt));
	pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
	pkt.server.service = service;

	struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	if (sendto(fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}

	int found = -1;
	while (1) {
		ssize_t n = recv(fd, &pkt, sizeof(pkt), 0);
		if (n < (ssize_t)sizeof(uint32_t))
			break;
		if (pkt.cmd != QRTR_TYPE_NEW_SERVER)
			continue;
		if (pkt.server.service == 0 && pkt.server.instance == 0 &&
		    pkt.server.node == 0 && pkt.server.port == 0)
			break;
		if (pkt.server.service == service) {
			memset(out, 0, sizeof(*out));
			out->sq_family = AF_QIPCRTR;
			out->sq_node = pkt.server.node;
			out->sq_port = pkt.server.port;
			found = 0;
		}
	}

	close(fd);
	return found;
}

static int qmi_txn(uint32_t service, uint16_t msg_id, uint16_t txn_id,
		   const uint8_t *req_tlvs, uint16_t req_tlv_len,
		   uint8_t *resp_buf, size_t resp_cap)
{
	struct sockaddr_qrtr dst;
	if (qrtr_lookup_svc(service, &dst) < 0)
		return -ENOENT;

	int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (fd < 0)
		return -errno;

	struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	uint8_t req[1024];
	if (7 + req_tlv_len > sizeof(req)) {
		close(fd);
		return -EINVAL;
	}
	req[0] = 0x00;
	put_le16(req + 1, txn_id);
	put_le16(req + 3, msg_id);
	put_le16(req + 5, req_tlv_len);
	if (req_tlv_len > 0 && req_tlvs)
		memcpy(req + 7, req_tlvs, req_tlv_len);

	if (sendto(fd, req, 7 + req_tlv_len, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
		int e = -errno;
		close(fd);
		return e;
	}

	ssize_t n;
	while ((n = recv(fd, resp_buf, resp_cap, 0)) >= 7) {
		if (resp_buf[0] == 0x02 &&
		    get_le16(resp_buf + 1) == txn_id &&
		    get_le16(resp_buf + 3) == msg_id) {
			close(fd);
			return (int)n;
		}
	}

	close(fd);
	return -ETIMEDOUT;
}

static const uint8_t *qmi_find_tlv(const uint8_t *resp, int resp_len,
				   uint8_t wanted_type, uint16_t *out_len)
{
	int off = 7;
	while (off + 3 <= resp_len) {
		uint8_t t = resp[off];
		uint16_t l = get_le16(resp + off + 1);
		off += 3;
		if (off + l > resp_len)
			break;
		if (t == wanted_type) {
			*out_len = l;
			return resp + off;
		}
		off += l;
	}
	return NULL;
}

static bool qmi_result_ok(const uint8_t *resp, int resp_len)
{
	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(resp, resp_len, 0x02, &len);
	if (!v || len < 4)
		return false;
	return get_le16(v) == 0;
}

struct modem_info {
	char imei[32];
	char imeisv[32];
	char meid[32];
	char mfr[64];
	char model[64];
	char rev[96];
	char imsi[24];
	char iccid[24];
	int sim_present;
	int rssi_dbm;
	int reg_state;
	uint8_t radio_if;
	uint16_t tac;
	uint32_t cell_id;
	int creg_mode;
	int cgreg_mode;
	uint16_t mcc;
	uint16_t mnc;
	char operator_name[64];

	/* Voice state */
	uint8_t last_call_id;

	/* Data state */
	char apn[64];
	char ip_type[16];
	uint32_t data_handle;
	int data_active;
	uint32_t ipv4_addr;
	uint32_t ipv4_dns1;

	/* SMS PDU prompt state */
	int waiting_sms_pdu;
	int sms_msg_ref;
	char sms_pdu[1024];
	size_t sms_pdu_len;
};

static void query_str_tlv(uint32_t svc, uint16_t msg_id, char *out, size_t cap)
{
	uint8_t buf[512];
	int n = qmi_txn(svc, msg_id, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n < 7 || !qmi_result_ok(buf, n))
		return;
	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(buf, n, 0x01, &len);
	if (v && len > 0) {
		size_t c = len < cap - 1 ? len : cap - 1;
		memcpy(out, v, c);
		out[c] = '\0';
	}
}

static void refresh_dms(struct modem_info *mi)
{
	uint8_t buf[512];
	int n = qmi_txn(QMI_SVC_DMS, QMI_DMS_GET_SERIAL_NUMBERS, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n >= 7 && qmi_result_ok(buf, n)) {
		uint16_t len = 0;
		const uint8_t *v;

		v = qmi_find_tlv(buf, n, 0x10, &len); /* MEID */
		if (v && len > 0 && len < sizeof(mi->meid)) {
			memcpy(mi->meid, v, len);
			mi->meid[len] = '\0';
		}
		v = qmi_find_tlv(buf, n, 0x11, &len); /* IMEI */
		if (v && len > 0 && len < sizeof(mi->imei)) {
			memcpy(mi->imei, v, len);
			mi->imei[len] = '\0';
		}
		v = qmi_find_tlv(buf, n, 0x12, &len); /* IMEISV */
		if (v && len > 0 && len < sizeof(mi->imeisv)) {
			memcpy(mi->imeisv, v, len);
			mi->imeisv[len] = '\0';
		}
	}
	query_str_tlv(QMI_SVC_DMS, QMI_DMS_GET_MFR, mi->mfr, sizeof(mi->mfr));
	query_str_tlv(QMI_SVC_DMS, QMI_DMS_GET_MODEL, mi->model, sizeof(mi->model));
	query_str_tlv(QMI_SVC_DMS, QMI_DMS_GET_REV, mi->rev, sizeof(mi->rev));
}

static void gsm7_decode(const uint8_t *in, size_t in_len, char *out, size_t out_cap)
{
	size_t out_pos = 0;
	unsigned int bit_pos = 0;
	size_t total_bits = in_len * 8;
	while (bit_pos + 7 <= total_bits && out_pos + 1 < out_cap) {
		size_t byte_idx = bit_pos / 8;
		unsigned int shift = bit_pos % 8;
		uint16_t val = in[byte_idx] >> shift;
		if (shift > 1 && byte_idx + 1 < in_len)
			val |= ((uint16_t)in[byte_idx + 1] << (8 - shift));
		uint8_t ch = val & 0x7f;
		if (ch == 0x0d || ch == 0x00)
			break;
		out[out_pos++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
		bit_pos += 7;
	}
	out[out_pos] = '\0';
}

static void ensure_sim_and_online(struct modem_info *mi)
{
	uint8_t buf[1024], req[128];

	/* 1. If SIM present but no primary GW app selected, activate USIM app via UIM 0x0038 */
	int n = qmi_txn(QMI_SVC_UIM, QMI_UIM_GET_CARD_STATUS, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n >= 7 && qmi_result_ok(buf, n)) {
		uint16_t len = 0;
		const uint8_t *v = qmi_find_tlv(buf, n, 0x10, &len);
		if (v && len >= 22) {
			uint16_t gw_pri = get_le16(v);
			uint8_t num_slots = v[8];
			mi->sim_present = (num_slots > 0 && v[9] == 1) ? 1 : 0;
			if (mi->sim_present && gw_pri == 0xffff) {
				/* Slot 0 header: card_state(9), upin_state(10), upin_ret(11), upuk_ret(12), err(13), num_apps(14) */
				uint8_t num_apps = v[14];
				size_t off = 15;
				for (uint8_t i = 0; i < num_apps && off + 7 <= len; i++) {
					uint8_t app_type = v[off];
					uint8_t aid_len = v[off + 6];
					if (off + 7 + aid_len > len)
						break;
					if (app_type == 2 && aid_len > 0 && aid_len <= 32) { /* USIM */
						uint8_t sc[2] = { 0x00, 0x01 }; /* PRIMARY_GW, activate */
						uint8_t app[34];
						app[0] = 0x01; /* slot 1 */
						app[1] = aid_len;
						memcpy(app + 2, v + off + 7, aid_len);
						size_t roff = 0;
						roff = tlv_append(req, roff, sizeof(req), 0x01, sc, 2);
						roff = tlv_append(req, roff, sizeof(req), 0x10, app, (uint16_t)(2 + aid_len));
						qmi_txn(QMI_SVC_UIM, QMI_UIM_CHANGE_PROV_SESSION, g_txn++,
							req, (uint16_t)roff, buf, sizeof(buf));
						break;
					}
					off += 7 + aid_len + 2;
				}
			}
		}
	}

	/* 2. Bring modem ONLINE (mode 0x00) if in low-power/offline mode */
	n = qmi_txn(QMI_SVC_DMS, QMI_DMS_GET_OP_MODE, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n >= 7 && qmi_result_ok(buf, n)) {
		uint16_t len = 0;
		const uint8_t *v = qmi_find_tlv(buf, n, 0x01, &len);
		if (v && len >= 1 && v[0] != 0x00) {
			uint8_t mode = 0x00;
			size_t roff = tlv_append(req, 0, sizeof(req), 0x01, &mode, 1);
			qmi_txn(QMI_SVC_DMS, QMI_DMS_SET_OP_MODE, g_txn++,
				req, (uint16_t)roff, buf, sizeof(buf));
		}
	}
}

static void refresh_uim(struct modem_info *mi)
{
	uint8_t buf[1024];
	int n = qmi_txn(QMI_SVC_UIM, QMI_UIM_GET_CARD_STATUS, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n < 7 || !qmi_result_ok(buf, n))
		return;
	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(buf, n, 0x10, &len);
	if (v && len >= 10) {
		uint8_t num_slots = v[8];
		mi->sim_present = (num_slots > 0 && v[9] == 1) ? 1 : 0;
	}
}

static int uim_read_transparent(uint16_t fid, const uint8_t *path, uint8_t path_len,
				uint16_t offset, uint16_t req_len,
				uint8_t *data_out, uint16_t *data_len,
				uint8_t *sw1, uint8_t *sw2)
{
	uint8_t req[64], resp[512];
	uint8_t sess[2] = { 0x00, 0x00 }; /* PRIMARY_GW */
	uint8_t fbuf[32];
	if (3 + path_len > sizeof(fbuf))
		return -EINVAL;
	put_le16(fbuf, fid);
	fbuf[2] = path_len;
	if (path_len > 0 && path)
		memcpy(fbuf + 3, path, path_len);
	uint8_t rd[4];
	put_le16(rd, offset);
	put_le16(rd + 2, req_len);

	size_t off = 0;
	off = tlv_append(req, off, sizeof(req), 0x01, sess, 2);
	off = tlv_append(req, off, sizeof(req), 0x02, fbuf, (uint16_t)(3 + path_len));
	off = tlv_append(req, off, sizeof(req), 0x03, rd, 4);

	int n = qmi_txn(QMI_SVC_UIM, QMI_UIM_READ_TRANSPARENT, g_txn++,
			req, (uint16_t)off, resp, sizeof(resp));
	if (n < 7)
		return -EIO;

	uint16_t len = 0;
	const uint8_t *cr = qmi_find_tlv(resp, n, 0x10, &len);
	if (cr && len >= 2) {
		*sw1 = cr[0];
		*sw2 = cr[1];
	} else {
		*sw1 = 0x6f;
		*sw2 = 0x00;
	}

	if (!qmi_result_ok(resp, n))
		return -EIO;

	const uint8_t *rv = qmi_find_tlv(resp, n, 0x11, &len);
	if (!rv || len < 2)
		return -EIO;
	uint16_t rlen = get_le16(rv);
	if (2 + rlen > len)
		rlen = len - 2;
	if (rlen > *data_len)
		rlen = *data_len;
	if (rlen > 0)
		memcpy(data_out, rv + 2, rlen);
	*data_len = rlen;
	return 0;
}

static void refresh_imsi_iccid(struct modem_info *mi)
{
	uint8_t buf[64], sw1 = 0, sw2 = 0;
	uint16_t dlen;

	if (!mi->sim_present)
		return;

	/* EF_IMSI (0x6F07) under 3F00 7FFF */
	uint8_t p_usim[] = { 0x00, 0x3f, 0xff, 0x7f };
	dlen = sizeof(buf);
	if (uim_read_transparent(0x6F07, p_usim, sizeof(p_usim), 0, 0,
				 buf, &dlen, &sw1, &sw2) == 0 && dlen >= 2) {
		uint8_t nbytes = buf[0];
		if (nbytes > dlen - 1)
			nbytes = dlen - 1;
		size_t pos = 0;
		for (uint8_t i = 1; i <= nbytes && pos + 2 < sizeof(mi->imsi); i++) {
			uint8_t lo = buf[i] & 0x0f;
			uint8_t hi = (buf[i] >> 4) & 0x0f;
			if (i == 1) {
				/* byte 1 low nibble is length/parity indicator */
				if (hi <= 9)
					mi->imsi[pos++] = (char)('0' + hi);
			} else {
				if (lo <= 9)
					mi->imsi[pos++] = (char)('0' + lo);
				if (hi <= 9 && pos + 1 < sizeof(mi->imsi))
					mi->imsi[pos++] = (char)('0' + hi);
			}
		}
		mi->imsi[pos] = '\0';
	}

	/* EF_ICCID (0x2FE2) under 3F00 */
	uint8_t p_mf[] = { 0x00, 0x3f };
	dlen = sizeof(buf);
	if (uim_read_transparent(0x2FE2, p_mf, sizeof(p_mf), 0, 0,
				 buf, &dlen, &sw1, &sw2) == 0 && dlen >= 1) {
		size_t pos = 0;
		for (uint16_t i = 0; i < dlen && pos + 2 < sizeof(mi->iccid); i++) {
			uint8_t lo = buf[i] & 0x0f;
			uint8_t hi = (buf[i] >> 4) & 0x0f;
			if (lo <= 9)
				mi->iccid[pos++] = (char)('0' + lo);
			if (hi <= 9 && pos + 1 < sizeof(mi->iccid))
				mi->iccid[pos++] = (char)('0' + hi);
		}
		mi->iccid[pos] = '\0';
	}
}

static void refresh_nas(struct modem_info *mi)
{
	uint8_t buf[512];
	int n = qmi_txn(QMI_SVC_NAS, QMI_NAS_GET_SIGNAL_STRENGTH, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n >= 7 && qmi_result_ok(buf, n)) {
		uint16_t len = 0;
		const uint8_t *v = qmi_find_tlv(buf, n, 0x01, &len);
		if (v && len >= 1)
			mi->rssi_dbm = (int8_t)v[0];
	}

	n = qmi_txn(QMI_SVC_NAS, QMI_NAS_GET_SERVING_SYSTEM, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n >= 7 && qmi_result_ok(buf, n)) {
		uint16_t len = 0;
		const uint8_t *v = qmi_find_tlv(buf, n, 0x01, &len);
		if (v && len >= 1) {
			mi->reg_state = v[0];
			if (len >= 6 && v[4] > 0)
				mi->radio_if = v[5];
		}
		v = qmi_find_tlv(buf, n, 0x12, &len);
		if (v && len >= 5) {
			uint16_t mcc = get_le16(v);
			uint16_t mnc = get_le16(v + 2);
			uint8_t dlen = v[4];
			mi->mcc = mcc;
			mi->mnc = mnc;
			if (5 + dlen <= len && dlen > 0) {
				gsm7_decode(v + 5, dlen, mi->operator_name, sizeof(mi->operator_name));
			} else if (mcc && mi->reg_state == 1) {
				snprintf(mi->operator_name, sizeof(mi->operator_name), "%u%02u", mcc, mnc);
			}
		}
		v = qmi_find_tlv(buf, n, 0x1d, &len); /* 3GPP Cell ID */
		if (v && len >= 4)
			mi->cell_id = get_le32(v);
		v = qmi_find_tlv(buf, n, 0x24, &len); /* LTE TAC */
		if (v && len >= 2)
			mi->tac = get_le16(v);
	}
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int send_sms_pdu_qmi(struct modem_info *mi, const char *hex)
{
	uint8_t raw[300];
	size_t raw_len = 0;
	while (hex[0] && hex[1] && raw_len < sizeof(raw)) {
		int hi = hex_nibble(hex[0]);
		int lo = hex_nibble(hex[1]);
		if (hi < 0 || lo < 0)
			break;
		raw[raw_len++] = (uint8_t)((hi << 4) | lo);
		hex += 2;
	}
	if (raw_len == 0)
		return -EINVAL;

	/* QMI_WMS_RAW_SEND TLV 0x01: format(1=0x06 GW_PP) + len(2 LE) + pdu[] */
	uint8_t msg_tlv[304];
	msg_tlv[0] = 0x06;
	put_le16(msg_tlv + 1, (uint16_t)raw_len);
	memcpy(msg_tlv + 3, raw, raw_len);

	uint8_t req[320];
	size_t req_len = tlv_append(req, 0, sizeof(req), 0x01, msg_tlv, (uint16_t)(3 + raw_len));

	uint8_t resp[256];
	int n = qmi_txn(QMI_SVC_WMS, QMI_WMS_RAW_SEND, g_txn++, req, (uint16_t)req_len, resp, sizeof(resp));
	if (n < 7 || !qmi_result_ok(resp, n))
		return -EIO;

	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(resp, n, 0x01, &len);
	if (v && len >= 2)
		mi->sms_msg_ref = get_le16(v);
	else
		mi->sms_msg_ref++;
	return 0;
}

static int voice_dial_qmi(struct modem_info *mi, const char *number)
{
	uint8_t req[128];
	uint8_t call_type = 0x00; /* voice */
	size_t off = 0;
	off = tlv_append(req, off, sizeof(req), 0x01, number, (uint16_t)strlen(number));
	off = tlv_append(req, off, sizeof(req), 0x10, &call_type, 1);

	uint8_t resp[256];
	int n = qmi_txn(QMI_SVC_VOICE, QMI_VOICE_DIAL_CALL, g_txn++, req, (uint16_t)off, resp, sizeof(resp));
	if (n < 7 || !qmi_result_ok(resp, n))
		return -EIO;

	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(resp, n, 0x10, &len);
	if (v && len >= 1)
		mi->last_call_id = v[0];
	return 0;
}

static int voice_call_action_qmi(uint16_t msg_id, uint8_t call_id)
{
	uint8_t req[16];
	size_t off = tlv_append(req, 0, sizeof(req), 0x01, &call_id, 1);
	uint8_t resp[256];
	int n = qmi_txn(QMI_SVC_VOICE, msg_id, g_txn++, req, (uint16_t)off, resp, sizeof(resp));
	return (n >= 7 && qmi_result_ok(resp, n)) ? 0 : -EIO;
}

static int data_start_qmi(struct modem_info *mi)
{
	uint8_t req[128];
	size_t off = 0;
	if (mi->apn[0])
		off = tlv_append(req, off, sizeof(req), 0x14, mi->apn, (uint16_t)strlen(mi->apn));

	uint8_t resp[256];
	int n = qmi_txn(QMI_SVC_WDS, QMI_WDS_START_NETWORK_IF, g_txn++, req, (uint16_t)off, resp, sizeof(resp));
	if (n < 7 || !qmi_result_ok(resp, n))
		return -EIO;

	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(resp, n, 0x01, &len);
	if (v && len >= 4)
		mi->data_handle = get_le32(v);
	mi->data_active = 1;

	/* Fetch IPv4 settings (best-effort) */
	uint32_t mask = 0x00001c10; /* IPv4 addr + DNS */
	uint8_t sreq[16];
	size_t soff = tlv_append(sreq, 0, sizeof(sreq), 0x10, &mask, 4);
	n = qmi_txn(QMI_SVC_WDS, QMI_WDS_GET_CUR_SETTINGS, g_txn++, sreq, (uint16_t)soff, resp, sizeof(resp));
	if (n >= 7 && qmi_result_ok(resp, n)) {
		v = qmi_find_tlv(resp, n, 0x1e, &len);
		if (v && len >= 4)
			mi->ipv4_addr = get_le32(v);
		v = qmi_find_tlv(resp, n, 0x15, &len);
		if (v && len >= 4)
			mi->ipv4_dns1 = get_le32(v);
	}
	return 0;
}

static int data_stop_qmi(struct modem_info *mi)
{
	uint8_t req[16];
	uint8_t hbuf[4];
	put_le32(hbuf, mi->data_handle);
	size_t off = tlv_append(req, 0, sizeof(req), 0x01, hbuf, 4);
	uint8_t resp[256];
	int n = qmi_txn(QMI_SVC_WDS, QMI_WDS_STOP_NETWORK_IF, g_txn++, req, (uint16_t)off, resp, sizeof(resp));
	mi->data_active = 0;
	mi->data_handle = 0;
	mi->ipv4_addr = 0;
	return (n >= 7 && qmi_result_ok(resp, n)) ? 0 : -EIO;
}

static void write_all(int fd, const char *s)
{
	size_t len = strlen(s);
	while (len > 0) {
		ssize_t w = write(fd, s, len);
		if (w <= 0)
			break;
		s += w;
		len -= (size_t)w;
	}
}

static void handle_at(int pty_fd, struct modem_info *mi, const char *cmd)
{
	char out[640];

	while (*cmd == ' ' || *cmd == '\t')
		cmd++;
	if (*cmd == '\0')
		return;

	/* Identity */
	if (strcasecmp(cmd, "AT+CGSN") == 0 || strcasecmp(cmd, "AT+GSN") == 0 ||
	    strcasecmp(cmd, "AT+CGSN=1") == 0) {
		if (!mi->imei[0])
			refresh_dms(mi);
		if (mi->imei[0]) {
			snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->imei);
			write_all(pty_fd, out);
		} else {
			write_all(pty_fd, "\r\nERROR\r\n");
		}
		return;
	}
	if (strcasecmp(cmd, "AT+CGSN=2") == 0) {
		if (!mi->imeisv[0])
			refresh_dms(mi);
		if (mi->imeisv[0]) {
			snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->imeisv);
			write_all(pty_fd, out);
		} else {
			write_all(pty_fd, "\r\nERROR\r\n");
		}
		return;
	}
	if (strcasecmp(cmd, "AT+MEID") == 0) {
		if (!mi->meid[0])
			refresh_dms(mi);
		if (mi->meid[0]) {
			snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->meid);
			write_all(pty_fd, out);
		} else if (mi->imei[0]) {
			snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->imei);
			write_all(pty_fd, out);
		} else {
			write_all(pty_fd, "\r\nERROR\r\n");
		}
		return;
	}
	if (strcasecmp(cmd, "AT+CGMI") == 0 || strcasecmp(cmd, "AT+GMI") == 0) {
		if (!mi->mfr[0])
			refresh_dms(mi);
		snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->mfr[0] ? mi->mfr : "QUALCOMM");
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT+CGMM") == 0 || strcasecmp(cmd, "AT+GMM") == 0) {
		if (!mi->model[0])
			refresh_dms(mi);
		snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->model[0] ? mi->model : "MSM8953");
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT+CGMR") == 0 || strcasecmp(cmd, "AT+GMR") == 0) {
		if (!mi->rev[0])
			refresh_dms(mi);
		snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->rev[0] ? mi->rev : "unknown");
		write_all(pty_fd, out);
		return;
	}

	/* SIM & Radio state */
	if (strcasecmp(cmd, "AT+CFUN?") == 0) {
		write_all(pty_fd, "\r\n+CFUN: 1\r\n\r\nOK\r\n");
		return;
	}
	if (strcasecmp(cmd, "AT+CPIN?") == 0) {
		refresh_uim(mi);
		if (mi->sim_present)
			write_all(pty_fd, "\r\n+CPIN: READY\r\n\r\nOK\r\n");
		else
			write_all(pty_fd, "\r\n+CME ERROR: 10\r\n");
		return;
	}
	if (strcasecmp(cmd, "AT+CIMI") == 0) {
		if (!mi->imsi[0]) {
			refresh_uim(mi);
			refresh_imsi_iccid(mi);
		}
		if (mi->imsi[0]) {
			snprintf(out, sizeof(out), "\r\n%s\r\n\r\nOK\r\n", mi->imsi);
			write_all(pty_fd, out);
		} else {
			write_all(pty_fd, "\r\n+CME ERROR: 10\r\n");
		}
		return;
	}
	if (strncasecmp(cmd, "AT+CRSM=", 8) == 0) {
		int rcmd = 0, fid = 0, p1 = 0, p2 = 0, p3 = 0;
		char data_hex[256] = {0}, path_hex[64] = {0};
		const char *s = cmd + 8;
		int fields[5] = {0};
		int fi = 0;
		while (fi < 5 && *s) {
			fields[fi++] = atoi(s);
			const char *c = strchr(s, ',');
			if (!c) { s = NULL; break; }
			s = c + 1;
		}
		if (fi < 5) {
			write_all(pty_fd, "\r\nERROR\r\n");
			return;
		}
		rcmd = fields[0]; fid = fields[1]; p1 = fields[2]; p2 = fields[3]; p3 = fields[4];
		if (s && *s == '"') {
			s++;
			const char *e = strchr(s, '"');
			if (e) {
				size_t l = (size_t)(e - s);
				if (l >= sizeof(data_hex)) l = sizeof(data_hex) - 1;
				memcpy(data_hex, s, l);
				data_hex[l] = '\0';
				s = e + 1;
				if (*s == ',') s++;
			}
		}
		if (s && *s == '"') {
			s++;
			const char *e = strchr(s, '"');
			if (e) {
				size_t l = (size_t)(e - s);
				if (l >= sizeof(path_hex)) l = sizeof(path_hex) - 1;
				memcpy(path_hex, s, l);
				path_hex[l] = '\0';
			}
		}

		uint8_t path[16];
		uint8_t plen = 0;
		size_t phlen = strlen(path_hex);
		for (size_t i = 0; i + 3 < phlen && plen + 2 <= sizeof(path); i += 4) {
			int a = hex_nibble(path_hex[i]);
			int b = hex_nibble(path_hex[i + 1]);
			int c = hex_nibble(path_hex[i + 2]);
			int d = hex_nibble(path_hex[i + 3]);
			if (a < 0 || b < 0 || c < 0 || d < 0)
				break;
			/* QMI UIM path uses little-endian 16-bit IDs */
			path[plen++] = (uint8_t)((c << 4) | d);
			path[plen++] = (uint8_t)((a << 4) | b);
		}
		if (plen == 0) {
			if (fid == 0x2FE2 || fid == 0x2F00) {
				path[0] = 0x00; path[1] = 0x3f; plen = 2;
			} else {
				path[0] = 0x00; path[1] = 0x3f;
				path[2] = 0xff; path[3] = 0x7f; plen = 4;
			}
		}

		if (rcmd == 176) { /* READ BINARY */
			uint8_t rbuf[256], sw1 = 0, sw2 = 0;
			uint16_t rlen = sizeof(rbuf);
			uint16_t off = (uint16_t)((p1 << 8) | p2);
			if (uim_read_transparent((uint16_t)fid, path, plen, off,
						 (uint16_t)(p3 > 0 ? p3 : 0),
						 rbuf, &rlen, &sw1, &sw2) == 0) {
				char hex[520];
				size_t hp = 0;
				for (uint16_t i = 0; i < rlen && hp + 2 < sizeof(hex); i++)
					hp += (size_t)snprintf(hex + hp, sizeof(hex) - hp, "%02X", rbuf[i]);
				hex[hp] = '\0';
				snprintf(out, sizeof(out), "\r\n+CRSM: %u,%u,\"%s\"\r\n\r\nOK\r\n", sw1, sw2, hex);
				write_all(pty_fd, out);
				return;
			}
			snprintf(out, sizeof(out), "\r\n+CRSM: %u,%u,\"\"\r\n\r\nOK\r\n",
				 sw1 ? sw1 : 0x6a, sw2 ? sw2 : 0x82);
			write_all(pty_fd, out);
			return;
		}
		if (rcmd == 192) { /* GET RESPONSE */
			uint8_t rbuf[256], sw1 = 0, sw2 = 0;
			uint16_t rlen = sizeof(rbuf);
			if (uim_read_transparent((uint16_t)fid, path, plen, 0, 0,
						 rbuf, &rlen, &sw1, &sw2) == 0 && rlen > 0) {
				/* GSM TS 11.11 15-byte transparent EF header */
				uint8_t hdr[15] = {
					0x00, 0x00,
					(uint8_t)(rlen >> 8), (uint8_t)(rlen & 0xff),
					(uint8_t)((fid >> 8) & 0xff), (uint8_t)(fid & 0xff),
					0x04, 0x00, 0x11, 0x00, 0x00, 0x01, 0x02,
					0x00, 0x00
				};
				char hex[40];
				for (int i = 0; i < 15; i++)
					snprintf(hex + i * 2, 3, "%02X", hdr[i]);
				snprintf(out, sizeof(out), "\r\n+CRSM: 144,0,\"%s\"\r\n\r\nOK\r\n", hex);
				write_all(pty_fd, out);
				return;
			}
			snprintf(out, sizeof(out), "\r\n+CRSM: %u,%u,\"\"\r\n\r\nOK\r\n",
				 sw1 ? sw1 : 0x6a, sw2 ? sw2 : 0x82);
			write_all(pty_fd, out);
			return;
		}
		write_all(pty_fd, "\r\nERROR\r\n");
		return;
	}

	/* Signal & Registration */
	if (strncasecmp(cmd, "AT+CREG=", 8) == 0) {
		mi->creg_mode = atoi(cmd + 8);
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}
	if (strncasecmp(cmd, "AT+CGREG=", 9) == 0) {
		mi->cgreg_mode = atoi(cmd + 9);
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}
	if (strncasecmp(cmd, "AT+CEREG=", 9) == 0) {
		mi->cgreg_mode = atoi(cmd + 9);
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}
	if (strcasecmp(cmd, "AT+CSQ") == 0) {
		refresh_nas(mi);
		int rssi_asu = 99;
		if (mi->rssi_dbm < -40 && mi->rssi_dbm >= -113) {
			rssi_asu = (mi->rssi_dbm + 113) / 2;
			if (rssi_asu < 0) rssi_asu = 0;
			if (rssi_asu > 31) rssi_asu = 31;
		}
		snprintf(out, sizeof(out), "\r\n+CSQ: %d,99\r\n\r\nOK\r\n", rssi_asu);
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT^HCSQ?") == 0) {
		refresh_nas(mi);
		if (mi->reg_state == 1) {
			int rssi = mi->rssi_dbm + 120;
			if (rssi < 0) rssi = 0;
			if (rssi > 96) rssi = 96;
			snprintf(out, sizeof(out), "\r\n^HCSQ:\"LTE\",%d,60,120,25\r\n\r\nOK\r\n", rssi);
		} else {
			snprintf(out, sizeof(out), "\r\n^HCSQ:\"NOSERVICE\"\r\n\r\nOK\r\n");
		}
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT+CREG?") == 0 || strcasecmp(cmd, "AT+CGREG?") == 0 ||
	    strcasecmp(cmd, "AT+CEREG?") == 0) {
		const char *tag = strcasecmp(cmd, "AT+CREG?") == 0 ? "+CREG" :
				  (strcasecmp(cmd, "AT+CGREG?") == 0 ? "+CGREG" : "+CEREG");
		int mode = strcasecmp(cmd, "AT+CREG?") == 0 ? mi->creg_mode : mi->cgreg_mode;
		if (mode == 0)
			mode = 2;
		refresh_nas(mi);
		int act = (mi->radio_if == 8) ? 7 : (mi->radio_if == 5 ? 2 : 0);
		if (mi->reg_state == 1)
			snprintf(out, sizeof(out), "\r\n%s: %d,1,\"%04X\",\"%08X\",%d\r\n\r\nOK\r\n",
				 tag, mode, mi->tac, mi->cell_id, act);
		else
			snprintf(out, sizeof(out), "\r\n%s: %d,0\r\n\r\nOK\r\n", tag, mode);
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?") == 0) {
		refresh_nas(mi);
		int act = (mi->radio_if == 8) ? 7 : (mi->radio_if == 5 ? 2 : 0);
		if (mi->reg_state == 1) {
			const char *name = mi->operator_name[0] ? mi->operator_name : "UNKNOWN";
			snprintf(out, sizeof(out),
				 "\r\n+COPS: 0,0,\"%s\",%d\r\n"
				 "+COPS: 0,1,\"%s\",%d\r\n"
				 "+COPS: 0,2,\"%u%02u\",%d\r\n\r\nOK\r\n",
				 name, act, name, act, mi->mcc, mi->mnc, act);
		} else {
			snprintf(out, sizeof(out), "\r\n+COPS: 0\r\n\r\nOK\r\n");
		}
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT+COPS?") == 0) {
		refresh_nas(mi);
		int act = (mi->radio_if == 8) ? 7 : (mi->radio_if == 5 ? 2 : 0);
		if (mi->reg_state == 1 && mi->operator_name[0])
			snprintf(out, sizeof(out), "\r\n+COPS: 0,0,\"%s\",%d\r\n\r\nOK\r\n", mi->operator_name, act);
		else
			snprintf(out, sizeof(out), "\r\n+COPS: 0\r\n\r\nOK\r\n");
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT^SYSINFOEX") == 0) {
		refresh_nas(mi);
		int sim_ok = mi->sim_present ? 1 : 0;
		if (mi->reg_state == 1) {
			if (mi->radio_if == 8)
				snprintf(out, sizeof(out), "\r\n^SYSINFOEX: 2,3,0,%d,0,6,\"LTE\",101,\"LTE\"\r\n\r\nOK\r\n", sim_ok);
			else if (mi->radio_if == 5)
				snprintf(out, sizeof(out), "\r\n^SYSINFOEX: 2,3,0,%d,0,3,\"WCDMA\",41,\"WCDMA\"\r\n\r\nOK\r\n", sim_ok);
			else
				snprintf(out, sizeof(out), "\r\n^SYSINFOEX: 2,3,0,%d,0,2,\"GSM\",1,\"GSM\"\r\n\r\nOK\r\n", sim_ok);
		} else {
			snprintf(out, sizeof(out), "\r\n^SYSINFOEX: 0,0,0,%d,0,0,\"NO SRV\",0,\"NO SRV\"\r\n\r\nOK\r\n", sim_ok);
		}
		write_all(pty_fd, out);
		return;
	}

	/* Voice calls (QMI Voice service 9) */
	if (strncasecmp(cmd, "ATD", 3) == 0) {
		char num[64];
		size_t j = 0;
		for (size_t i = 3; cmd[i] && cmd[i] != ';' && j < sizeof(num) - 1; i++)
			num[j++] = cmd[i];
		num[j] = '\0';
		if (num[0] && voice_dial_qmi(mi, num) == 0)
			write_all(pty_fd, "\r\nOK\r\n");
		else
			write_all(pty_fd, "\r\n+CME ERROR: 30\r\n");
		return;
	}
	if (strcasecmp(cmd, "ATA") == 0) {
		if (voice_call_action_qmi(QMI_VOICE_ANSWER_CALL, mi->last_call_id ? mi->last_call_id : 1) == 0)
			write_all(pty_fd, "\r\nOK\r\n");
		else
			write_all(pty_fd, "\r\nERROR\r\n");
		return;
	}
	if (strcasecmp(cmd, "ATH") == 0 || strcasecmp(cmd, "AT+CHUP") == 0 ||
	    strncasecmp(cmd, "AT+CHLD=", 8) == 0) {
		uint8_t cid = mi->last_call_id ? mi->last_call_id : 1;
		if (strncasecmp(cmd, "AT+CHLD=1", 9) == 0 && isdigit((unsigned char)cmd[9]))
			cid = (uint8_t)(cmd[9] - '0');
		if (voice_call_action_qmi(QMI_VOICE_END_CALL, cid) == 0)
			write_all(pty_fd, "\r\nOK\r\n");
		else
			write_all(pty_fd, "\r\nOK\r\n");
		return;
	}
	if (strcasecmp(cmd, "AT+CLCC") == 0) {
		uint8_t resp[512];
		int n = qmi_txn(QMI_SVC_VOICE, QMI_VOICE_GET_ALL_CALL_INFO, g_txn++, NULL, 0, resp, sizeof(resp));
		if (n >= 7 && qmi_result_ok(resp, n)) {
			uint16_t len = 0;
			const uint8_t *v = qmi_find_tlv(resp, n, 0x01, &len);
			if (v && len >= 1) {
				uint8_t cnt = v[0];
				size_t off = 1;
				for (uint8_t i = 0; i < cnt && off + 7 <= len; i++) {
					uint8_t cid = v[off];
					uint8_t state = v[off + 1];
					uint8_t dir = v[off + 3];
					mi->last_call_id = cid;
					snprintf(out, sizeof(out), "\r\n+CLCC: %u,%u,%u,0,0,\"\",129\r\n",
						 cid, dir ? 1 : 0, state);
					write_all(pty_fd, out);
					off += 7;
				}
			}
		}
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}

	/* SMS (QMI WMS service 5) */
	if (strncasecmp(cmd, "AT+CMGS=", 8) == 0) {
		mi->waiting_sms_pdu = 1;
		mi->sms_pdu_len = 0;
		mi->sms_pdu[0] = '\0';
		write_all(pty_fd, "\r\n> ");
		return;
	}
	if (strcasecmp(cmd, "AT+CPMS?") == 0) {
		write_all(pty_fd, "\r\n+CPMS: \"SM\",0,0,\"SM\",0,0,\"SM\",0,0\r\n\r\nOK\r\n");
		return;
	}
	if (strcasecmp(cmd, "AT+CSCA?") == 0) {
		write_all(pty_fd, "\r\n+CSCA: \"\",129\r\n\r\nOK\r\n");
		return;
	}

	/* Mobile Data (QMI WDS service 1) */
	if (strncasecmp(cmd, "AT+CGDCONT=", 11) == 0) {
		const char *p = strchr(cmd, '"');
		if (p) {
			p++;
			const char *e = strchr(p, '"');
			if (e) {
				size_t l = (size_t)(e - p);
				if (l >= sizeof(mi->ip_type)) l = sizeof(mi->ip_type) - 1;
				memcpy(mi->ip_type, p, l);
				mi->ip_type[l] = '\0';
				p = strchr(e + 1, '"');
				if (p) {
					p++;
					e = strchr(p, '"');
					if (e) {
						l = (size_t)(e - p);
						if (l >= sizeof(mi->apn)) l = sizeof(mi->apn) - 1;
						memcpy(mi->apn, p, l);
						mi->apn[l] = '\0';
					}
				}
			}
		}
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}
	if (strncasecmp(cmd, "AT^NDISDUP=", 11) == 0) {
		const char *comma = strchr(cmd + 11, ',');
		int enable = comma ? atoi(comma + 1) : 0;
		if (enable) {
			if (data_start_qmi(mi) == 0)
				write_all(pty_fd, "\r\nOK\r\n");
			else
				write_all(pty_fd, "\r\n+CME ERROR: 30\r\n");
		} else {
			data_stop_qmi(mi);
			write_all(pty_fd, "\r\nOK\r\n");
		}
		return;
	}
	if (strcasecmp(cmd, "AT+CGACT?") == 0) {
		snprintf(out, sizeof(out), "\r\n+CGACT: 1,%d\r\n\r\nOK\r\n", mi->data_active);
		write_all(pty_fd, out);
		return;
	}
	if (strcasecmp(cmd, "AT^DHCP?") == 0) {
		if (mi->data_active && mi->ipv4_addr) {
			snprintf(out, sizeof(out),
				 "\r\n^DHCP: %08X,FFFFFF00,%08X,%08X,%08X,%08X,0,0\r\n\r\nOK\r\n",
				 mi->ipv4_addr, mi->ipv4_addr, mi->ipv4_addr,
				 mi->ipv4_dns1, mi->ipv4_dns1);
			write_all(pty_fd, out);
		} else {
			write_all(pty_fd, "\r\nERROR\r\n");
		}
		return;
	}

	/* Standard init/harmless OK */
	write_all(pty_fd, "\r\nOK\r\n");
}

static int open_pty_link(char *slave_out, size_t cap)
{
	int mfd = posix_openpt(O_RDWR | O_NOCTTY);
	if (mfd < 0)
		return -1;
	if (grantpt(mfd) < 0 || unlockpt(mfd) < 0) {
		close(mfd);
		return -1;
	}
	if (ptsname_r(mfd, slave_out, cap) != 0) {
		close(mfd);
		return -1;
	}
	chmod(slave_out, 0666);

	struct termios tio;
	if (tcgetattr(mfd, &tio) == 0) {
		cfmakeraw(&tio);
		tcsetattr(mfd, TCSANOW, &tio);
	}

	unlink(PTY_LINK_PATH);
	if (symlink(slave_out, PTY_LINK_PATH) < 0) {
		fprintf(stderr, "symlink %s -> %s failed: %s\n",
			PTY_LINK_PATH, slave_out, strerror(errno));
		close(mfd);
		return -1;
	}
	chmod(PTY_LINK_PATH, 0666);
	return mfd;
}

int main(int argc, char **argv)
{
	struct modem_info mi;
	memset(&mi, 0, sizeof(mi));

	for (int i = 0; i < 30; i++) {
		refresh_dms(&mi);
		if (mi.imei[0])
			break;
		usleep(500000);
	}
	ensure_sim_and_online(&mi);
	refresh_uim(&mi);
	refresh_imsi_iccid(&mi);
	refresh_nas(&mi);

	if (argc > 1 && strcmp(argv[1], "--probe") == 0) {
		printf("IMEI=%s\n", mi.imei);
		printf("IMEISV=%s\n", mi.imeisv);
		printf("MEID=%s\n", mi.meid);
		printf("MFR=%s\n", mi.mfr);
		printf("MODEL=%s\n", mi.model);
		printf("REV=%s\n", mi.rev);
		printf("SIM_PRESENT=%d\n", mi.sim_present);
		printf("IMSI=%s\n", mi.imsi);
		printf("ICCID=%s\n", mi.iccid);
		printf("RSSI_DBM=%d\n", mi.rssi_dbm);
		printf("REG_STATE=%d\n", mi.reg_state);
		printf("RAT=%u\n", mi.radio_if);
		printf("TAC=0x%04X\n", mi.tac);
		printf("CELL_ID=0x%08X\n", mi.cell_id);
		printf("OPERATOR=%s\n", mi.operator_name);
		return mi.imei[0] ? 0 : 1;
	}

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	char slave_path[64];
	int mfd = open_pty_link(slave_path, sizeof(slave_path));
	if (mfd < 0) {
		fprintf(stderr, "failed to create PTY %s\n", PTY_LINK_PATH);
		return 1;
	}
	fprintf(stderr, "[qmi_at_bridge] %s -> %s (IMEI=%s IMEISV=%s SIM=%d)\n",
		PTY_LINK_PATH, slave_path,
		mi.imei[0] ? mi.imei : "unknown",
		mi.imeisv[0] ? mi.imeisv : "unknown",
		mi.sim_present);

	char line[512];
	size_t llen = 0;

	while (g_running) {
		struct pollfd pfd = { .fd = mfd, .events = POLLIN };
		int pr = poll(&pfd, 1, 1000);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pr == 0)
			continue;

		char buf[256];
		ssize_t n = read(mfd, buf, sizeof(buf));
		if (n <= 0) {
			usleep(50000);
			continue;
		}
		for (ssize_t i = 0; i < n; i++) {
			char c = buf[i];
			if (mi.waiting_sms_pdu) {
				if (c == 0x1a) { /* Ctrl-Z: submit PDU */
					mi.sms_pdu[mi.sms_pdu_len] = '\0';
					mi.waiting_sms_pdu = 0;
					char out[64];
					if (send_sms_pdu_qmi(&mi, mi.sms_pdu) == 0) {
						snprintf(out, sizeof(out), "\r\n+CMGS: %d\r\n\r\nOK\r\n", mi.sms_msg_ref);
						write_all(mfd, out);
					} else {
						write_all(mfd, "\r\n+CMS ERROR: 500\r\n");
					}
					mi.sms_pdu_len = 0;
				} else if (c == 0x1b) { /* ESC: cancel */
					mi.waiting_sms_pdu = 0;
					mi.sms_pdu_len = 0;
					write_all(mfd, "\r\nOK\r\n");
				} else if (c != '\r' && c != '\n' && mi.sms_pdu_len < sizeof(mi.sms_pdu) - 1) {
					mi.sms_pdu[mi.sms_pdu_len++] = c;
				}
				continue;
			}
			if (c == '\r' || c == '\n') {
				if (llen > 0) {
					line[llen] = '\0';
					handle_at(mfd, &mi, line);
					llen = 0;
				}
			} else if (llen < sizeof(line) - 1) {
				line[llen++] = c;
			}
		}
	}

	unlink(PTY_LINK_PATH);
	close(mfd);
	return 0;
}
