/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * CEVA `ke` microkernel scheduler bridged to a Zephyr cooperative thread.
 *
 * Design:
 *   - All CEVA work runs on a single dedicated thread (the "ceva" thread).
 *   - ISRs and ke_event_set() callers post to a binary semaphore.
 *   - The thread loops: take(sem) -> rwip_schedule() -> repeat.
 *   - Cooperative priority avoids interleaving with Zephyr Host calling
 *     bt_send() (which runs on the system workqueue or BT TX thread):
 *     critical CEVA ke state is only touched on the ceva thread or while
 *     k_sched_lock() is held by an HCI driver send path.
 *
 * NOTE: rwip_schedule() is the documented main loop call for CEVA's
 * controller. It returns when there is no more work; we then block on
 * the semaphore until the next event.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>

/* 本模块对外提供的 CEVA 适配层声明。 */
#include "ceva_port.h"

/* 使用已有的 CEVA BTDM 日志模块，日志等级由 Kconfig 配置决定。 */
LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

/*
 * CEVA 协议栈提供的主调度入口（声明在 modules/rwip/api/rwip.h）。
 * 每次调用会处理当前已经排队的 CEVA 任务，直到暂时没有任务可做再返回。
 */
extern void rwip_schedule(void);

/*
 * 调度线程的“门铃”。初始值为 0 表示线程先睡眠，最大值为 1 表示这是
 * 二值信号量：连续多次唤醒只需要保留一次“有活要干”的通知。
 */
K_SEM_DEFINE(ceva_port_sched_sem, 0, 1);

/* 给 CEVA 专用线程分配固定大小的栈，大小由 Kconfig 配置。 */
static K_THREAD_STACK_DEFINE(ceva_thread_stack,
			     CONFIG_BT_CTLR_CEVA_BTDM_RX_STACK_SIZE);
/* 保存 Zephyr 线程对象；创建线程时由 k_thread_create() 填充。 */
static struct k_thread ceva_thread_data;
/* 保存线程 ID，后面用于给线程命名等操作。 */
static k_tid_t          ceva_thread_tid;
/*
 * 记录线程是否已经创建。原子变量可避免两个调用者同时启动两条 CEVA
 * 调度线程。
 */
static atomic_t         ceva_thread_running = ATOMIC_INIT(0);

/*
 * 有新的 CEVA 任务时，叫醒负责处理 CEVA 的专用线程。
 *
 * 这里不直接运行 CEVA 调度器，只是把信号量置为可用：无论调用者是
 * 普通线程还是中断服务程序，都能很快返回；真正耗时的调度工作留给
 * ceva_thread_entry() 在专用线程中完成。
 */
void ceva_port_sched_wake(void)
{
	/* k_sem_give() 可在中断中调用，因此这里可以安全地只按一下“门铃”。 */
	k_sem_give(&ceva_port_sched_sem);
}

/*
 * CEVA 调度线程的主循环，也就是 CEVA 协议栈真正干活的地方。
 *
 * 它平时睡在信号量上，不占 CPU。有人调用 ceva_port_sched_wake() 后，
 * 它醒来并调用 rwip_schedule()，让 CEVA 协议栈把当前积压的工作处理完；
 * rwip_schedule() 返回后再继续睡，等待下一次唤醒。
 */
static void ceva_thread_entry(void *a, void *b, void *c)
{
	/* Zephyr 线程入口统一带三个参数；本线程不需要它们。 */
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/* 留一条启动日志，方便确认 CEVA 调度线程确实已经跑起来。 */
	LOG_INF("CEVA scheduler thread started");

	/* 线程生命周期内一直重复“等通知、处理任务”这两个动作。 */
	for (;;) {
		/* 没有新任务就无限期休眠，不做空转轮询。 */
		k_sem_take(&ceva_port_sched_sem, K_FOREVER);
#if defined(CONFIG_CEVA_PORT_HCI_BYPASS_EIF)
		/*
		 * Structured HCI packets must enter the vendor stack from this
		 * thread, before the resulting kernel messages are scheduled.
		 */
		ceva_port_hci_direct_drain();
#endif
		/* 收到通知后，把 CEVA 当前排队的工作一次处理到暂时为空。 */
		rwip_schedule();
	}
}

/*
 * 创建并启动唯一的 CEVA 调度线程。
 *
 * 这个函数可以被初始化流程重复调用：第一次会创建线程，之后发现线程
 * 已经启动就直接成功返回，避免误创建第二个调度线程而同时操作同一套
 * CEVA 内核状态。
 */
int ceva_port_ke_thread_start(void)
{
	/* 原子地设为“已启动”；旧值为 1 说明别的调用者已经完成启动。 */
	if (atomic_set(&ceva_thread_running, 1) == 1) {
		return 0; /* 已经在运行，按成功处理。 */
	}

	/*
	 * 用上面预留的线程对象和栈创建协作式 CEVA 线程，并立即开始运行。
	 * 优先级来自 RX_PRIO，0 表示没有额外线程选项，K_NO_WAIT 表示不延迟启动。
	 */
	ceva_thread_tid = k_thread_create(&ceva_thread_data,
		ceva_thread_stack,
		K_THREAD_STACK_SIZEOF(ceva_thread_stack),
		ceva_thread_entry, NULL, NULL, NULL,
		CONFIG_BT_CTLR_CEVA_BTDM_RX_PRIO,
		0, K_NO_WAIT);

	/* 给调试器和线程列表一个容易识别的名字。 */
	k_thread_name_set(ceva_thread_tid, "ceva_btdm");
	/* 创建请求已提交给 Zephyr，初始化流程可以继续。 */
	return 0;
}

/*流程 A:主机发一条 HCI 命令给 CEVA(下行)


Zephyr Host ──► hci_ceva_btdm.c:ceva_send()
		     │
		     ▼ ceva_port_eif_h2c_push()  (EIF桥, porting)
		CEVA 收到字节(像 UART 收到)
		     │ 要处理,得叫醒调度器
		     ▼ ceva_port_sched_wake()   ← 【ke.c 的门铃!】
		ke.c 线程被唤醒 ──► rwip_schedule() ──► CEVA 处理命令


流程 B:CEVA 有事件要上报给主机(上行)


硬件事件 ──► CEVA IP 触发中断
	      │
	      ▼ irq.c 的 ISR:清硬件 + ceva_port_sched_wake()  ← 【ke.c 门铃】
	      ▼ ke.c 线程 rwip_schedule() ──► CEVA 产生 HCI event
	      ▼ CEVA 通过 EIF 回调
	      ▼ ceva_port_eif 的 c2h callback ──► bt_recv ──► Zephyr Host		*/
