/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr HCI driver for the CEVA RivieraWaves BT5.2 controller running
 * on the OpenTitan ceva_btdm IP block.
 *
 * Architecture:
 *
 *   ┌─ Zephyr Host ──────────┐                  ┌─ CEVA Controller ─┐
 *   │  bt_send(net_buf) ─────┼─► hci_ceva.send  │                    │
 *   │                        │      │           │                    │
 *   │                        │      │ H:4 frame │                    │
 *   │                        │      ▼           │                    │
 *   │                        │  port_eif_h2c   ─┼─► fake EIF .read   │
 *   │                        │     ring buf     │      │             │
 *   │                        │                  │      ▼             │
 *   │                        │                  │   h4tl parser      │
 *   │                        │                  │      │             │
 *   │                        │                  │   hci_send_2_ctrl  │
 *   │  bt_recv(net_buf) ◄────┤  hci_ceva.recv   │                    │
 *   │                        │      ▲           │                    │
 *   │                        │  c2h cb (parser) │                    │
 *   │                        │      ▲           │                    │
 *   │                        │  port_eif (.write)◄──── h4tl writer ◄ │
 *   │                        │                  │   hci_send_2_host  │
 *   └────────────────────────┘                  └────────────────────┘
 *
 * The driver does NOT call hci_send_2_controller / hci_send_2_host
 * directly -- it only deals with H:4 byte streams. The fake EIF
 * (modules/hal_ceva_btdm/porting/ceva_port_eif.c) lets unmodified CEVA
 * h4tl.c handle framing.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/hci_raw.h>
#include <zephyr/bluetooth/buf.h>
#include <zephyr/drivers/bluetooth.h>
#include <zephyr/sys/printk.h>

#define LOG_LEVEL CONFIG_BT_HCI_DRIVER_LOG_LEVEL
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(hci_ceva_btdm);

#include "ceva_port.h"

#define DT_DRV_COMPAT lowrisc_ceva_btdm

/* H:4 packet types (Bluetooth Core, Vol. 4, Part A). */
#define H4_CMD  0x01
#define H4_ACL  0x02
#define H4_SCO  0x03
#define H4_EVT  0x04
#define H4_ISO  0x05

/* ------------------------------------------------------------------ */
/* Per-instance state                                                  */
/* ------------------------------------------------------------------ */

struct ceva_hci_data {
	bt_hci_recv_t      recv;
	const struct device *self;

	/* Streaming H:4 parser state for controller -> host direction. */
	enum {
		PARSE_TYPE,
		PARSE_HDR,
		PARSE_PAYLOAD,
		PARSE_DISCARD,
	}                  pstate;
	uint8_t            ptype;
	uint8_t            phdr[4];
	uint8_t            phdr_have;
	uint8_t            phdr_need;
	uint16_t           ppl_have;
	uint16_t           ppl_need;
	struct net_buf    *pbuf;
};

/* ------------------------------------------------------------------ */
/* H:4 header sizes per type                                           */
/* ------------------------------------------------------------------ */
static uint8_t h4_hdr_size(uint8_t type)
{
	switch (type) {
	case H4_CMD: return 3;          /* opcode(2) + plen(1) */
	case H4_ACL: return 4;          /* handle(2) + len(2) */
	case H4_SCO: return 3;          /* handle(2) + len(1) */
	case H4_EVT: return 2;          /* event(1) + plen(1) */
	case H4_ISO: return 4;          /* handle(2) + len(2) */
	default:     return 0;
	}
}

static uint16_t h4_payload_len(uint8_t type, const uint8_t *hdr)
{
	switch (type) {
	case H4_CMD: return hdr[2];
	case H4_ACL: return sys_get_le16(&hdr[2]);
	case H4_SCO: return hdr[2];
	case H4_EVT: return hdr[1];
	case H4_ISO: return sys_get_le16(&hdr[2]) & 0x3FFF;
	default:     return 0;
	}
}

static void trace_hci_tx(uint8_t type, const struct net_buf *buf)
{
 if (type == H4_CMD && buf->len >= 3) {
  printk("CEVA HCI TX cmd opcode=0x%04x plen=%u\n",
	  sys_get_le16(buf->data), buf->data[2]);
 } else {
  printk("CEVA HCI TX type=0x%02x len=%u\n", type, buf->len);
 }
}

static void trace_hci_rx(const struct net_buf *buf)
{
 if (buf->len < 3) {
  printk("CEVA HCI RX short len=%u\n", buf->len);
  return;
 }

 if (buf->data[0] != H4_EVT) {
  printk("CEVA HCI RX type=0x%02x len=%u\n", buf->data[0], buf->len);
  return;
 }

 switch (buf->data[1]) {
 case BT_HCI_EVT_CMD_COMPLETE:
  if (buf->len >= 7) {
   printk("CEVA HCI RX cc opcode=0x%04x status=0x%02x len=%u\n",
	  sys_get_le16(&buf->data[4]), buf->data[6], buf->len);
  } else {
   printk("CEVA HCI RX cc short len=%u\n", buf->len);
  }
  break;
 case BT_HCI_EVT_CMD_STATUS:
  if (buf->len >= 7) {
   printk("CEVA HCI RX cs opcode=0x%04x status=0x%02x len=%u\n",
	  sys_get_le16(&buf->data[5]), buf->data[3], buf->len);
  } else {
   printk("CEVA HCI RX cs short len=%u\n", buf->len);
  }
  break;
 default:
  printk("CEVA HCI RX evt=0x%02x plen=%u len=%u\n",
	 buf->data[1], buf->data[2], buf->len);
  break;
 }
}

/* ------------------------------------------------------------------ */
/* C2H: streaming H:4 parser -> net_buf -> recv()                      */
/* ------------------------------------------------------------------ */

static struct net_buf *alloc_rx_buf(uint8_t type, const uint8_t *hdr)
{
	switch (type) {
	case H4_EVT: {
		bool discardable = false;
		switch (hdr[0]) {
		case BT_HCI_EVT_LE_META_EVENT:
			/* Adv reports etc are discardable; LL-conn isn't.
			 * Be permissive and allow discard. */
			discardable = true;
			break;
		default:
			break;
		}
		return bt_buf_get_evt(hdr[0], discardable, K_NO_WAIT);
	}
	case H4_ACL:
		return bt_buf_get_rx(BT_BUF_ACL_IN, K_NO_WAIT);
	case H4_ISO:
#if defined(CONFIG_BT_ISO)
		return bt_buf_get_rx(BT_BUF_ISO_IN, K_NO_WAIT);
#else
		return NULL;
#endif
	default:
		return NULL;
	}
}

static void parser_reset(struct ceva_hci_data *d)
{
	if (d->pbuf) {
		net_buf_unref(d->pbuf);
		d->pbuf = NULL;
	}
	d->pstate    = PARSE_TYPE;
	d->phdr_have = 0;
	d->phdr_need = 0;
	d->ppl_have  = 0;
	d->ppl_need  = 0;
	d->ptype     = 0;
}

static void deliver_rx_buf(struct ceva_hci_data *d)
{
	struct net_buf *buf = d->pbuf;
 int err;

	d->pbuf = NULL;
 trace_hci_rx(buf);
	if (d->recv) {
	err = d->recv(d->self, buf);
	printk("CEVA HCI RX delivered err=%d\n", err);
	} else {
		net_buf_unref(buf);
	}
	d->pstate = PARSE_TYPE;
}

static void c2h_feed(const uint8_t *data, size_t len, void *ctx)//CEVA 吐过来的是连续字节流(像 TCP),不保证一次刚好是一个完整包。可能一次给半个包,也可能一次给两个半包。c2h_feed 必须自己把字节流重新切成完整的 HCI 包。
{
	struct ceva_hci_data *d = ctx;

	while (len) {
		switch (d->pstate) { // 读 1 字节,判断包类型(CMD/ACL/EVT...算出这个类型的头部多长

		case PARSE_TYPE:
			d->ptype     = *data++;
			len--;
			d->phdr_need = h4_hdr_size(d->ptype);
			if (d->phdr_need == 0) {
				LOG_ERR("Bad H:4 type 0x%02x", d->ptype);
				parser_reset(d);
				return;
			}
			d->phdr_have = 0;
			d->pstate    = PARSE_HDR;
			break;

		case PARSE_HDR: { // 攒够头部字节 → 从头部解析出"负载多长"
			size_t take = MIN(len, (size_t)(d->phdr_need - d->phdr_have));
			memcpy(&d->phdr[d->phdr_have], data, take);
			d->phdr_have += take;
			data         += take;
			len          -= take;
			if (d->phdr_have == d->phdr_need) {
				d->ppl_need = h4_payload_len(d->ptype, d->phdr);
				d->ppl_have = 0;
				d->pbuf     = alloc_rx_buf(d->ptype, d->phdr);
				if (d->pbuf == NULL) {
					LOG_WRN("dropping HCI pkt type=0x%02x len=%u",
						d->ptype, d->ppl_need);
					d->pstate = d->ppl_need ? PARSE_DISCARD : PARSE_TYPE;
				} else {
					net_buf_add_mem(d->pbuf, d->phdr, d->phdr_need);
					if (d->ppl_need == 0u) {
						deliver_rx_buf(d);
					} else {
						d->pstate = PARSE_PAYLOAD;
					}
				}
			}
			break;
		}

		case PARSE_PAYLOAD: {
			size_t take = MIN(len, (size_t)(d->ppl_need - d->ppl_have));
			if (net_buf_tailroom(d->pbuf) < take) {
				LOG_ERR("net_buf overflow type=0x%02x", d->ptype);
				parser_reset(d);
				return;
			}
			net_buf_add_mem(d->pbuf, data, take);
			d->ppl_have += take;
			data        += take;
			len         -= take;
			if (d->ppl_have == d->ppl_need) {
				deliver_rx_buf(d);
			}
			break;
		}

		case PARSE_DISCARD: { // 攒够负载字节 → 一个完整包装配完成!
			size_t take = MIN(len, (size_t)(d->ppl_need - d->ppl_have));
			d->ppl_have += take;
			data        += take;
			len         -= take;
			if (d->ppl_have == d->ppl_need) {
				d->pstate = PARSE_TYPE;
			}
			break;
		}
		}
	}
}

/* ------------------------------------------------------------------ */
/* Driver vtable                                                       */
/* ------------------------------------------------------------------ */

static int ceva_hci_open(const struct device *dev, bt_hci_recv_t recv)
{                                                //存下主机给的"收包函数"
	struct ceva_hci_data *d = dev->data;
	int err;

	d->recv = recv; //// ① 存下主机的"收包回调"主机给驱动
	d->self   = dev;
	parser_reset(d); //// ② 解析器归零

	ceva_port_eif_c2h_register(c2h_feed, d); // ③ ★ 把上行回调注册给移植层   驱动给移植层

#if defined(CONFIG_BT_CEVA_BTDM_BRINGUP_LOOPBACK)
	LOG_WRN("BRINGUP_LOOPBACK enabled -- ceva_port_init() skipped");
	ARG_UNUSED(err);
	return 0;
#else
	err = ceva_port_init();// // HCI 驱动打开 → 触发整个 CEVA 控制器开机
	if (err) {
		LOG_ERR("ceva_port_init failed: %d", err);
		ceva_port_eif_c2h_register(NULL, NULL);
		return err;
	}
	/* T8.11d: secondary self-test — print RADIOCNTL1 readback when console is ready */
	printk("CEVA HCI open: RADIOCNTL1(IP) now=0x%08x\n", ceva_port_radiocntl1_readback());
	LOG_INF("CEVA HCI bridge open");
	return 0;
#endif
} // 所以开机不是 Zephyr 主动调的,是 HCI 驱动被 open 的那一刻触发的。bt_enable() → 找到这个 HCI 设备
  // → .open() → ceva_port_init() → CEVA 通电启动。

static int ceva_hci_close(const struct device *dev)
{
	struct ceva_hci_data *d = dev->data;
	ceva_port_eif_c2h_register(NULL, NULL);
	d->recv = NULL;
	parser_reset(d);
	return 0;
}
//bt_send() → hci_ceva.send() → ceva_port_eif_h2c_push() → fake EIF .read() → h4tl parser → hci_send_2_ctrl()
static int ceva_hci_send(const struct device *dev, struct net_buf *buf) // 主机 → 控制器
{
	ARG_UNUSED(dev);
	uint8_t type; // 1) 把 Zephyr 内部的 buf 类型,翻译成 H:4 包类型字节
	int err;

	switch (bt_buf_get_type(buf)) {
	case BT_BUF_CMD:     type = H4_CMD; break;//// 0x01 命令
	case BT_BUF_ACL_OUT: type = H4_ACL; break;//// 0x02 ACL 数据
#if defined(CONFIG_BT_ISO)
	case BT_BUF_ISO_OUT: type = H4_ISO;
		break; // ISO数据 → 0x05
#endif
	default:
		LOG_ERR("Unsupported tx buf type %u", bt_buf_get_type(buf));
		net_buf_unref(buf);
		return -EINVAL;
	}

#if defined(CONFIG_BT_CEVA_BTDM_BRINGUP_LOOPBACK)
	/* Phase-8 step 2: catch HCI_Reset (OGF=0x03 OCF=0x0003 -> opcode 0x0C03)
	 * and answer with a synthesised Command Complete event so bt_enable()
	 * can return success even before the CEVA controller is wired up. */
	if (type == H4_CMD && buf->len >= 3) {
		uint16_t opcode = sys_get_le16(&buf->data[0]);
		if (opcode == BT_HCI_OP_RESET) {
			static const uint8_t cc_reset[] = {
				H4_EVT,
				BT_HCI_EVT_CMD_COMPLETE, 0x04,
				0x01,           /* num_cmd_pkts */
				0x03, 0x0C,     /* opcode LE */
				0x00,           /* status: success */
			};
			LOG_INF("loopback: HCI_Reset -> CC(success)");
			net_buf_unref(buf);
			c2h_feed(cc_reset, sizeof(cc_reset),
				 (void *)dev->data);
			return 0;
		}
	}
#endif

#if defined(CONFIG_CEVA_PORT_HCI_BYPASS_EIF)
	err = ceva_port_hci_direct_inject(type, buf->data, buf->len);
	if (err == -ENOTSUP) {
		/*
		 * Keep unsupported optional packet types operational while making
		 * the fallback visible to acceptance logs.
		 */
		ceva_port_hci_direct_note_eif_fallback();
		err = ceva_port_eif_h2c_push(&type, 1);
		if (err == 0) {
			err = ceva_port_eif_h2c_push(buf->data, buf->len);
		}
	}
#else
	err = ceva_port_eif_h2c_push(&type, 1); //// 先 1 字节类型
	if (err == 0) {
		err = ceva_port_eif_h2c_push(buf->data, buf->len); //// 再 N 字节内容
	}
#endif
	if (err) {
		LOG_ERR("h2c push failed: %d", err);
	}
	 trace_hci_tx(type, buf);
	 net_buf_unref(buf); // 用完归还缓冲
	 return err;
}

static DEVICE_API(bt_hci, ceva_hci_api) = {
	.open  = ceva_hci_open,
	.close = ceva_hci_close,
	.send  = ceva_hci_send,
};

#define CEVA_HCI_INIT(inst)							\
	static struct ceva_hci_data ceva_hci_data_##inst;			\
	DEVICE_DT_INST_DEFINE(inst, NULL, NULL,					\
			      &ceva_hci_data_##inst, NULL,			\
			      POST_KERNEL,					\
			      CONFIG_KERNEL_INIT_PRIORITY_DEVICE,		\
			      &ceva_hci_api);

DT_INST_FOREACH_STATUS_OKAY(CEVA_HCI_INIT) //// 对每个启用的 ceva_btdm 节点各实例化一个

/*开机后(init.c 跑完),porting 层进入"待命"状态。所有运行时活动都围绕一个核心设计:
CEVA 协议栈(vendor 的 rwip_schedule())只能在一个固定线程上跑,不能在 ISR 里跑,也不能多线程同时跑。
所以任何"要让 CEVA 干活"的触发,都不直接干活,而是按一下门铃,让那个专用线程醒来跑 rwip_schedule()。
*/

// 给 Zephyr 的设备模型(device framework)。注册后,这个设备就在系统的设备列表里了,主机能找到它。
