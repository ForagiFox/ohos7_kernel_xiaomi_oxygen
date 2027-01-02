/*
 * Minimal QMI-over-QRTR to AT PTY bridge for OpenHarmony / Oniro 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * Bridges standard AT commands issued by OHOS libril_vendor.z.so (/dev/ttyUSB0)
 * directly to the real MSM8953 modem's QMI DMS/NAS/UIM services over AF_QIPCRTR.
 *
 * Currently supported QMI queries:
 *   - DMS (service 2): Get Device Serial Numbers (IMEI / IMEISV), MFR, Model, Rev
 *   - UIM (service 11): Get Card Status (SIM presence/state)
 *   - NAS (service 3): Get Signal Strength, Get Serving System (operator/reg)
 *
 * Cross-compile (static, zero external libs):
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -o qmi_at_bridge qmi_at_bridge.c
 */

#define _GNU_SOURCE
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

#define QMI_SVC_DMS 2
#define QMI_SVC_NAS 3
#define QMI_SVC_UIM 11

#define QMI_DMS_GET_MFR            0x0021
#define QMI_DMS_GET_MODEL          0x0022
#define QMI_DMS_GET_REV            0x0023
#define QMI_DMS_GET_SERIAL_NUMBERS 0x0025

#define QMI_NAS_GET_SIGNAL_STRENGTH 0x0020
#define QMI_NAS_GET_SERVING_SYSTEM  0x0024

#define QMI_UIM_GET_CARD_STATUS     0x002f

#define PTY_LINK_PATH "/dev/ttyUSB0"

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig)
{
	(void)sig;
	g_running = 0;
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
}

/* Look up a QMI service via kernel QRTR nameserver (port QRTR_PORT_CTRL). */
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

/* Send a simple QMI request (no TLVs) and receive response payload (after QMI header). */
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

	struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	/* Standard QMI service message header (7 bytes):
	 * [0] type (0x00 = request)
	 * [1..2] txn_id (LE)
	 * [3..4] msg_id (LE)
	 * [5..6] tlv_len (LE)
	 */
	uint8_t req[256];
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
		uint8_t type = resp_buf[0];
		uint16_t rtxn = get_le16(resp_buf + 1);
		uint16_t rmsg = get_le16(resp_buf + 3);
		if (type == 0x02 && rtxn == txn_id && rmsg == msg_id) {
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
	char imeisv[16];
	char mfr[64];
	char model[64];
	char rev[96];
	int sim_present;
	int rssi_dbm;
	int reg_state;
	char operator_name[64];
};

static uint16_t g_txn = 1;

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
		const uint8_t *v = qmi_find_tlv(buf, n, 0x11, &len); /* IMEI */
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

static void refresh_uim(struct modem_info *mi)
{
	uint8_t buf[1024];
	int n = qmi_txn(QMI_SVC_UIM, QMI_UIM_GET_CARD_STATUS, g_txn++, NULL, 0, buf, sizeof(buf));
	if (n < 7 || !qmi_result_ok(buf, n))
		return;
	uint16_t len = 0;
	const uint8_t *v = qmi_find_tlv(buf, n, 0x10, &len);
	/* TLV 0x10: index_gw_pri(2) index_1x(2) index_gw_sec(2) index_1x_sec(2) num_slots(1) [card_state(1)...] */
	if (v && len >= 10) {
		uint8_t num_slots = v[8];
		mi->sim_present = 0;
		if (num_slots > 0 && len >= 10)
			mi->sim_present = (v[9] == 1) ? 1 : 0; /* 1 = PRESENT */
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
		if (v && len >= 1)
			mi->reg_state = v[0]; /* 1 = REGISTERED */
		v = qmi_find_tlv(buf, n, 0x12, &len); /* current_plmn */
		if (v && len >= 5) {
			uint8_t dlen = v[4];
			if (5 + dlen <= len && dlen > 0) {
				size_t c = dlen < sizeof(mi->operator_name) - 1 ? dlen : sizeof(mi->operator_name) - 1;
				memcpy(mi->operator_name, v + 5, c);
				mi->operator_name[c] = '\0';
			}
		}
	}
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
	char out[256];

	while (*cmd == ' ' || *cmd == '\t')
		cmd++;
	if (*cmd == '\0')
		return;

	if (strcasecmp(cmd, "AT") == 0 ||
	    strncasecmp(cmd, "ATE", 3) == 0 ||
	    strncasecmp(cmd, "ATV", 3) == 0 ||
	    strncasecmp(cmd, "ATQ", 3) == 0 ||
	    strncasecmp(cmd, "AT+CMEE=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CMGF=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CNMI=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CREG=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CGREG=", 9) == 0 ||
	    strncasecmp(cmd, "AT+CEREG=", 9) == 0 ||
	    strncasecmp(cmd, "AT+CTZU=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CLIP=", 8) == 0 ||
	    strncasecmp(cmd, "AT+COPS=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CFUN=", 8) == 0 ||
	    strncasecmp(cmd, "AT+CSCS=", 8) == 0 ||
	    strncasecmp(cmd, "AT^", 3) == 0) {
		write_all(pty_fd, "\r\nOK\r\n");
		return;
	}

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

	if (strcasecmp(cmd, "AT+CFUN?") == 0) {
		write_all(pty_fd, "\r\n+CFUN: 1\r\n\r\nOK\r\n");
		return;
	}

	if (strcasecmp(cmd, "AT+CPIN?") == 0) {
		refresh_uim(mi);
		if (mi->sim_present)
			write_all(pty_fd, "\r\n+CPIN: READY\r\n\r\nOK\r\n");
		else
			write_all(pty_fd, "\r\n+CME ERROR: 10\r\n"); /* SIM not inserted */
		return;
	}

	if (strcasecmp(cmd, "AT+CSQ") == 0) {
		refresh_nas(mi);
		int rssi_asu = 99;
		if (mi->rssi_dbm < -50 && mi->rssi_dbm >= -113) {
			rssi_asu = (mi->rssi_dbm + 113) / 2;
			if (rssi_asu < 0) rssi_asu = 0;
			if (rssi_asu > 31) rssi_asu = 31;
		}
		snprintf(out, sizeof(out), "\r\n+CSQ: %d,99\r\n\r\nOK\r\n", rssi_asu);
		write_all(pty_fd, out);
		return;
	}

	if (strcasecmp(cmd, "AT+CREG?") == 0) {
		refresh_nas(mi);
		snprintf(out, sizeof(out), "\r\n+CREG: 0,%d\r\n\r\nOK\r\n",
			 mi->reg_state == 1 ? 1 : 0);
		write_all(pty_fd, out);
		return;
	}

	if (strcasecmp(cmd, "AT+CGREG?") == 0) {
		refresh_nas(mi);
		snprintf(out, sizeof(out), "\r\n+CGREG: 0,%d\r\n\r\nOK\r\n",
			 mi->reg_state == 1 ? 1 : 0);
		write_all(pty_fd, out);
		return;
	}

	if (strcasecmp(cmd, "AT+CEREG?") == 0) {
		refresh_nas(mi);
		snprintf(out, sizeof(out), "\r\n+CEREG: 0,%d\r\n\r\nOK\r\n",
			 mi->reg_state == 1 ? 1 : 0);
		write_all(pty_fd, out);
		return;
	}

	if (strcasecmp(cmd, "AT+COPS?") == 0) {
		refresh_nas(mi);
		if (mi->reg_state == 1 && mi->operator_name[0])
			snprintf(out, sizeof(out), "\r\n+COPS: 0,0,\"%s\",7\r\n\r\nOK\r\n", mi->operator_name);
		else
			snprintf(out, sizeof(out), "\r\n+COPS: 0\r\n\r\nOK\r\n");
		write_all(pty_fd, out);
		return;
	}

	if (strcasecmp(cmd, "AT+CPMS?") == 0) {
		write_all(pty_fd, "\r\n+CPMS: \"SM\",0,0,\"SM\",0,0,\"SM\",0,0\r\n\r\nOK\r\n");
		return;
	}

	/* Default harmless OK for unknown init probes */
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

	/* Wait briefly for QMI DMS on boot */
	for (int i = 0; i < 30; i++) {
		refresh_dms(&mi);
		if (mi.imei[0])
			break;
		usleep(500000);
	}
	refresh_uim(&mi);
	refresh_nas(&mi);

	if (argc > 1 && strcmp(argv[1], "--probe") == 0) {
		printf("IMEI=%s\n", mi.imei);
		printf("IMEISV=%s\n", mi.imeisv);
		printf("MFR=%s\n", mi.mfr);
		printf("MODEL=%s\n", mi.model);
		printf("REV=%s\n", mi.rev);
		printf("SIM_PRESENT=%d\n", mi.sim_present);
		printf("RSSI_DBM=%d\n", mi.rssi_dbm);
		printf("REG_STATE=%d\n", mi.reg_state);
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
	fprintf(stderr, "[qmi_at_bridge] %s -> %s (IMEI=%s SIM=%d)\n",
		PTY_LINK_PATH, slave_path, mi.imei[0] ? mi.imei : "unknown", mi.sim_present);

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
