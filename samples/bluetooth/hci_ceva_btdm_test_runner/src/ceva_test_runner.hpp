/* SPDX-License-Identifier: Apache-2.0 */

#ifndef CEVA_TEST_RUNNER_HPP_
#define CEVA_TEST_RUNNER_HPP_

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>

#include "ceva_sidechannel.hpp"

/*
 * Single shared firmware image for both boards. Role (MASTER == the
 * hci_ceva_btdm_central_gatt scan/connect/GATT-client path, SLAVE == the
 * hci_ceva_btdm_ble_audio_data advertise/GATT-server path) is decided at
 * runtime over the UART1 side channel instead of by which sample directory
 * was built, so one case table can cover what used to need two mirrored
 * samples. CONFIG_CEVA_TC_PROTOCOL_LEADER only decides who speaks first in
 * the handshake (avoids both sides waiting on each other); the leader always
 * takes the SLAVE/advertiser role so it lines up with run_two_core_vphy.sh's
 * existing --peripheral-elf/--central-elf log labelling.
 */
/* Case table. Each case is role-agnostic at this level: the table just names
 * the case and says whether it's safe to include in a future RUN_ALL sweep.
 * `encrypt_connect` (full SMP-SC ECDH) would need run_in_all=false per the
 * known ~3400x-sim software-P-256 wall — see ARCHITECT_HANDOFF docs — but
 * isn't in this table yet (not implemented). Keep this in sync with
 * CONFIG_CEVA_TC_SELECT's meaning in Kconfig. */
struct CevaTestCase {
	const char *name;
	bool run_in_all;
	int group;
};

constexpr CevaTestCase kCaseTable[] = {
	{"connect", true, 1},	  /* 0 */
	{"disconnect", true, 1},	  /* 1 */
	{"cancel_connect", true, 1}, /* 2 */
	/* 3: composite G1A — dle_request + conn_param_update + phy_update run on
	 * ONE shared connection (run_g1a), saving two scan-align waits. Emits a
	 * per-procedure CASE <proc> PASS. See PLAN_testcase_runall_groups_v1 §3.1. */
	{"g1a", true, 1},
	{"passive_scan", true, 2}, /* 4 */
	{"active_scan", true, 2},  /* 5 */
	{"adv_nonconn", true, 2},  /* 6 */
	{"adv_direct_ind", true, 2}, /* 7 */
	{"filter_duplicates", true, 2}, /* 8 */
	{"whitelist", true, 2}, /* 9 */
	{"random_address", true, 2}, /* 10 */
	{"encrypt_connect_ll", true, 3}, /* 11 */
	{"iso_cis_smoke", true, 4}, /* 12 */
};
constexpr int kCaseTableSize = static_cast<int>(sizeof(kCaseTable) / sizeof(kCaseTable[0]));
constexpr int kCaseIdxG1a = 3;
constexpr int kCaseIdxPassiveScan = 4;
constexpr int kCaseIdxActiveScan = 5;
constexpr int kCaseIdxAdvNonconn = 6;
constexpr int kCaseIdxAdvDirectInd = 7;
constexpr int kCaseIdxFilterDuplicates = 8;
constexpr int kCaseIdxWhitelist = 9;
constexpr int kCaseIdxRandomAddress = 10;
constexpr int kCaseIdxEncryptConnectLl = 11;
constexpr int kCaseIdxIsoCisSmoke = 12;

constexpr bt_addr_le_t kCevaMasterDirectedAddr = {
	.type = BT_ADDR_LE_RANDOM,
	.a = {.val = {0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xE6}},
};

class CevaTestRunner {
public:
	CevaTestRunner(const device *uart1, bool protocol_leader);

	int start();

	/* Public because file-scope trampolines (BT_CONN_CB_DEFINE,
	 * BT_GATT_SERVICE_DEFINE, k_work callbacks all require plain C function
	 * pointers, not member functions) forward into these. */
	void on_connected(bt_conn *conn, uint8_t err);
	void on_disconnected(bt_conn *conn, uint8_t reason);
	void on_device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			     net_buf_simple *ad);
	uint8_t on_discover(bt_conn *conn, const bt_gatt_attr *attr,
			   bt_gatt_discover_params *params);
	uint8_t on_notify(bt_conn *conn, bt_gatt_subscribe_params *params,
			 const void *data, uint16_t length);
	void on_write_work();
	ssize_t on_gatt_write(bt_conn *conn, const bt_gatt_attr *attr, const void *buf,
			     uint16_t len, uint16_t offset, uint8_t flags);
	void on_ccc_changed(const bt_gatt_attr *attr, uint16_t value);
	void on_disconnect_work();
	void on_filter_duplicates_work();
	void on_encrypt_ll_connect_timeout_work();
	void on_encrypt_ll_work();
	void on_encrypt_ll_timeout_work();
	void on_security_changed(bt_conn *conn, bt_security_t level, enum bt_security_err err);
	void on_iso_timeout_work();
	/* G1A parameter-procedure completion callbacks (wired via
	 * BT_CONN_CB_DEFINE trampolines). Each is gated on g1a_active_ + the
	 * matching g1a_step_ so only the in-flight procedure's callback gives the
	 * orchestrator sem (and a spurious le_param_updated from the initial
	 * connect can't satisfy a later procedure's wait). */
	void on_data_len_updated(bt_conn *conn, struct bt_conn_le_data_len_info *info);
	void on_param_updated(bt_conn *conn, uint16_t interval, uint16_t latency, uint16_t timeout);
	void on_phy_updated(bt_conn *conn, struct bt_conn_le_phy_info *phy);

private:
	enum class Role { kMaster, kSlave };

	bool wait_for(const char *expected);
	void run_as_master();
	void run_as_slave();
	void start_scan();
	void start_write();
	int start_advertising();
	int ensure_random_identity();
	int start_ll_encryption();
	int provision_ll_encryption_ltk(bt_conn *conn);
	int start_iso_cis_hci_smoke();
	void finish_iso_skip(const char *reason);
	void report_case_pass();

	/* RUN_ALL-only (CONFIG_CEVA_TC_RUN_ALL=y). Unused in single-case mode. */
	void barrier(const char *token);
	void reset_state();
	void run_all();
	void run_slave_body(int case_idx);

	/* G1A composite case: one shared connection, 3 LL parameter procedures
	 * (dle / conn_param / phy) issued by the master in sequence, then torn
	 * down. Master is arbiter (issues each procedure, its completion callback
	 * gives case_done_sem_); the slave just stays connected and acks the
	 * per-procedure DONE tokens (the slave controller auto-responds to
	 * peer-initiated procedures). */
	void run_g1a();
	void run_g1a_slave();
	int g1a_issue_proc(int step);

	CevaSidechannel sidechannel_;
	bool protocol_leader_;
	Role role_ = Role::kMaster;
	int case_index_ = 0;

	/* RUN_ALL: latches once a case's pass condition fires (on_notify for the
	 * connect case under the dual-role image, on_disconnected for the
	 * disconnect cases, on_*_updated for g1a) so report_case_pass() is
	 * idempotent per case and a late second trigger can't re-fire it and
	 * corrupt a later case_index_. Cleared by reset_state(). */
	bool case_passed_ = false;

	/* RUN_ALL orchestrator sync: signalled by the pass-condition callback
	 * (running on the BT/system-workqueue thread) to wake the main-thread
	 * orchestrator, which then performs the blocking DONE barrier exchange.
	 * Blocking RX must stay off the BT thread. Unused in single-case mode. */
	k_sem case_done_sem_;

	/* Master-side state (ported from hci_ceva_btdm_central_gatt/src/main.c). */
	bt_conn *central_conn_ = nullptr;
	bt_gatt_discover_params discover_params_{};
	bt_gatt_subscribe_params subscribe_params_{};
	uint16_t write_value_handle_ = 0U;
	k_work_delayable write_work_{};
	uint32_t write_seq_ = 0U;

	/* disconnect/cancel_connect cases: master tears the link (or the pending
	 * connection attempt) down shortly after kicking it off instead of
	 * running the GATT chain. */
	k_work_delayable disconnect_work_{};

	/* G2 scan/advertising cases: scan-only cases do not connect. The master
	 * counts matching advertising reports and reports PASS from the scan
	 * callback once the case-specific evidence is observed. */
	uint32_t scan_reports_seen_ = 0U;
	uint32_t scan_rsp_reports_seen_ = 0U;
	k_work_delayable filter_duplicates_work_{};
	bool filter_duplicates_window_open_ = false;
	uint8_t random_adv_id_ = BT_ID_DEFAULT;
	bool random_adv_id_ready_ = false;
	k_work_delayable encrypt_ll_connect_timeout_work_{};
	k_work_delayable encrypt_ll_work_{};
	k_work_delayable encrypt_ll_timeout_work_{};
	bool encrypt_ll_done_ = false;
	k_work_delayable iso_timeout_work_{};
	bool iso_done_ = false;
	bool iso_cig_configured_ = false;
	uint8_t iso_cig_id_ = 1U;
	uint16_t iso_cis_handle_ = 0U;

	/* Slave-side state (ported from hci_ceva_btdm_ble_audio_data/src/main.c). */
	bt_conn *peripheral_conn_ = nullptr;
	bool notify_enabled_ = false;
	bool first_write_seen_ = false;

	/* G1A composite-case state (run_g1a). g1a_active_ tells on_connected /
	 * on_disconnected / the procedure callbacks that the shared-connection
	 * envelope is driving (vs a normal per-case connect); g1a_step_ (0=dle,
	 * 1=conn_param, 2=phy) tells each procedure callback whether IT is the
	 * in-flight one. */
	bool g1a_active_ = false;
	/* Sentinel -1 = "no procedure in flight" (used during the shared-connection
	 * wait so an implicit le_*_updated callback at connect can't satisfy step
	 * 0's take); 0=dle, 1=conn_param, 2=phy once the loop is driving. */
	int g1a_step_ = -1;
};

#endif
