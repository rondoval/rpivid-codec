/* SPDX-License-Identifier: GPL-2.0 */
/*
 * hw.c - the block: its registers and interrupt (hw_locate.c), its clock
 * (hw_clock.c), the claim, the interrupt server and the decode task brought
 * up with the first session and down at the frontend's idle; the queue the
 * sessions feed; the reset guard's prepare (docs/architecture.md sections 8.1
 * and 8.4).
 */
#include <rpivid_private.h> /* first: __NOLIBBASE__ for the proto headers below */
#include <proto/exec.h>

#include <debug.h>
#include <driver_task.h>
#include <iomem.h>
#include <memory.h>
#include <timing.h>

#include "hevc_d_hw.h"

#define PREPARE_WAIT_US 10000u             /* the reset guard's wait for the block's lines to drop */
#define PREPARE_POLL_US 100u               /* how often the wait looks at them */

/* The IOMMU's registers read here (Linux's bcm2712-iommu.c), by word */
enum iommu_register : u8
{
	IOMMU_CTRL = 0x00 / sizeof(u32),    /* bit 0: it translates */
	IOMMU_PT_BASE = 0x04 / sizeof(u32), /* where its page table is, for the log */
	IOMMU_BYPASS_START = 0x1C / sizeof(u32), /* the addresses it lets through, for the log */
	IOMMU_BYPASS_END = 0x20 / sizeof(u32),
};
#define IOMMU_CTRL_ENABLE 1u

/**
 * resources_open() - devicetree.resource and mailbox.resource.
 * @hw: the hardware layer's state
 *
 * Return: TRUE with both; FALSE with the cause logged.
 */
static BOOL resources_open(struct rp_hw *hw)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	hw->DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
	hw->MailboxBase = OpenResource((CONST_STRPTR) "mailbox.resource");
	if (hw->DeviceTreeBase == NULL || hw->MailboxBase == NULL)
	{
		Kprintf("[rpivid] devicetree.resource or mailbox.resource missing\n");
		return FALSE;
	}
	return TRUE;
}

/**
 * pool_make() - The DMA pool over the Fast RAM the block and the ISP reach, once.
 * @base:           the library base
 * @DeviceTreeBase: devicetree.resource
 *
 * Every buffer the block or the ISP touches comes from it (architecture.md section 9): the
 * regions of Emu68's RAM wholly within reach, so that every frame imports.  A
 * region is a MemHeader the pool allocates anywhere in, so one that crosses
 * the reach cannot be cut: it is left out whole.
 *
 * Return: TRUE with base->pool set.
 */
static BOOL pool_make(struct RpividBase *base, APTR DeviceTreeBase)
{
	if (base->pool != NULL)
		return TRUE;
	dma_mem_init(&base->dma_ctx, base->SysBase);
	if (!rp_reach_find(base, DeviceTreeBase))
		return FALSE;
	base->pool = dma_pool_create(&base->dma_ctx);
	return base->pool != NULL;
}

/**
 * iommu_passes() - Whether the block's addresses reach the memory as they are.
 * @hw: the hardware layer's state, the block claimed and clocked
 *
 * The windows of the device tree hold only while the IOMMU does not
 * translate: translating by a table of somebody else's, it would send the
 * block's pictures anywhere.  It is shared with the camera's front end, so it is
 * read, never written.
 *
 * Return: TRUE if they do; FALSE with the registers logged.
 */
static BOOL iommu_passes(const struct rp_hw *hw)
{
	if (hw->iommu == NULL)
		return TRUE;
	const u32 ctrl = mmio_read32(&hw->iommu[IOMMU_CTRL]);
	if ((ctrl & IOMMU_CTRL_ENABLE) == 0)
		return TRUE;
	Kprintf("[rpivid] the IOMMU translates: ctrl %08lx, table %08lx, bypass %08lx to %08lx\n", (ULONG)ctrl,
	        (ULONG)mmio_read32(&hw->iommu[IOMMU_PT_BASE]), (ULONG)mmio_read32(&hw->iommu[IOMMU_BYPASS_START]),
	        (ULONG)mmio_read32(&hw->iommu[IOMMU_BYPASS_END]));
	return FALSE;
}

/**
 * version_known() - Whether the block is the one this module drives.
 * @hw: the hardware layer's state, the block claimed and clocked
 *
 * Return: TRUE if its version register says so; FALSE with the version logged.
 */
static BOOL version_known(const struct rp_hw *hw)
{
	const u32 version = apb_read(&hw->dev, RPI_VERSION);
	if (version != HEVC_D_VERSION)
		Kprintf("[rpivid] version %08lx, not %08lx\n", (ULONG)version, (ULONG)HEVC_D_VERSION);
	return version == HEVC_D_VERSION;
}

/**
 * block_serve() - The block's interrupts enabled and served: the task, then the server that signals it.
 * @hw: the hardware layer's state, the block claimed and clocked
 *
 * The interrupt control register is set up as Linux's driver sets it: the
 * two activity enables, then a read written back to clear whatever was
 * latched.
 *
 * Return: TRUE; FALSE with the cause logged (rp_hw_down() undoes what was done).
 */
static BOOL block_serve(struct rp_hw *hw)
{
	struct ExecBase *SysBase = hw->base->SysBase;

	hw->ictrl_found = irq_read(&hw->dev, ARG_IC_ICTRL);
	hw->ictrl_taken = TRUE;
	irq_write(&hw->dev, ARG_IC_ICTRL, ARG_IC_ICTRL_ACTIVE1_EN_SET | ARG_IC_ICTRL_ACTIVE2_EN_SET);
	irq_write(&hw->dev, ARG_IC_ICTRL, irq_read(&hw->dev, ARG_IC_ICTRL));

	if (!int_service_open(SysBase, &hw->interrupts))
	{
		Kprintf("[rpivid] no %s and no %s\n", INTERRUPTNAME, INT_GIC400_NAME);
		return FALSE;
	}
	if (drv_task_spawn(SysBase, hw, (APTR)rp_hw_task, RP_TASK_NAME, RP_TASK_STACK, RP_TASK_PRIORITY) != 0)
	{
		Kprintf("[rpivid] no decode task\n");
		return FALSE;
	}
	hw->isr.ictrl = hw->dev.base_irq;
	hw->server.is_Node.ln_Type = NT_INTERRUPT;
	hw->server.is_Node.ln_Pri = 0;
	hw->server.is_Node.ln_Name = (char *)RP_TASK_NAME;
	hw->server.is_Data = &hw->isr;
	hw->server.is_Code = (APTR)rp_hw_isr;
	LONG error = int_line_resolve(&hw->interrupts, hw->DeviceTreeBase, &hw->irq_interrupt, &hw->irq_line);
	if (error == INTERR_OK)
		error = int_line_add_server(&hw->interrupts, &hw->irq_line, &hw->server);
	if (error != INTERR_OK)
	{
		Kprintf("[rpivid] no interrupt server on the block's interrupt: error %ld\n", error);
		return FALSE;
	}
	hw->server_added = TRUE;
	return TRUE;
}

/**
 * rp_hw_up() - The block found, claimed, clocked and served; the task running.
 * @hw:   the hardware layer's state, zeroed here first
 * @base: the library base
 *
 * Under sessions_lock, at the first session.  A failure once the block is
 * claimed takes everything down again.
 *
 * Return: 0, or -1 with the cause logged.
 */
int rp_hw_up(struct rp_hw *hw, struct RpividBase *base)
{
	struct ExecBase *SysBase = base->SysBase;

	memset(hw, 0, sizeof(*hw));
	hw->base = base;
	hw->dev.SysBase = SysBase;
	InitSemaphore(&hw->queue_lock);
	drv_waitq_init(&hw->waitq);
	_NewMinList(&hw->queue);
	_NewMinList(&hw->phase1_done);

	if (!resources_open(hw) || !pool_make(base, hw->DeviceTreeBase))
		return -1;
	hw->dev.pool = base->pool;
	hw->dev.dma_offset = (u32)base->reach.offset;
	if (!rp_block_locate(hw))
		return -1;
	if (!hw_claim_take(SysBase, &hw->claim, (CONST_STRPTR)RP_HEVC_CLAIM))
	{
		Kprintf("[rpivid] the block is another driver's\n");
		return -1;
	}
	hw->claimed = TRUE;
	/* in this order: no register of the block or its IOMMU is touched before the clock is known to run */
	if (!rp_clock_on(hw) || !iommu_passes(hw) || !version_known(hw) || !block_serve(hw))
	{
		rp_hw_down(hw);
		return -1;
	}
	return 0;
}

/**
 * rp_hw_down() - The inverse of rp_hw_up(), as far as it got; nothing may be in the block.
 * @hw: the hardware layer's state
 *
 * The task joined, the server removed, the register and the clock as found,
 * the slots freed, the claim released, the pool shrunk.
 */
void rp_hw_down(struct rp_hw *hw)
{
	struct RpividBase *base = hw->base;
	struct ExecBase *SysBase = base->SysBase;

	if (hw->server_added)
	{
		int_line_rem_server(&hw->interrupts, &hw->irq_line, &hw->server);
		hw->server_added = FALSE;
	}
	drv_task_join(SysBase, &hw->task);
	int_service_close(SysBase, &hw->interrupts);
	if (hw->ictrl_taken)
		irq_write(&hw->dev, ARG_IC_ICTRL, hw->ictrl_found | ARG_IC_ICTRL_ALL_IRQ_MASK);
	hw->ictrl_taken = FALSE; /* before the clock stops: the reset guard's prepare then touches nothing */
	rp_clock_off(hw);
	for (unsigned int i = 0; i < RP_SLOTS; i++)
	{
		hwbuf_free(&hw->dev, &hw->slots[i].coeff);
		hwbuf_free(&hw->dev, &hw->slots[i].pu);
	}
	if (hw->claimed)
	{
		hw_claim_release(SysBase, &hw->claim);
		hw->claimed = FALSE;
	}
	drv_waitq_cleanup(&hw->waitq, SysBase);
	if (base->pool != NULL)
		dma_pool_shrink(base->pool);
	hw->dev.base_irq = NULL;
	hw->dev.base_h265 = NULL;
}

/**
 * rp_hw_slots_want() - The slots are to hold a picture of this size.
 * @hw:     the hardware layer's state
 * @width:  the coded width
 * @height: the coded height
 *
 * Linux's sizes: the coefficients a picture's area, the prediction units a
 * quarter of it, each rounded up.  The task grows a slot that is short
 * before it uses it (rp_hw_task()), so this only raises the wish.
 */
void rp_hw_slots_want(struct rp_hw *hw, u32 width, u32 height)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	size_t wxh = (size_t)width * height;
	size_t coeff = hevc_d_round_up_size(wxh);
	size_t pu = hevc_d_round_up_size(wxh / 4);
	ObtainSemaphore(&hw->queue_lock);
	if (coeff > hw->slot_coeff_want)
		hw->slot_coeff_want = coeff;
	if (pu > hw->slot_pu_want)
		hw->slot_pu_want = pu;
	ReleaseSemaphore(&hw->queue_lock);
}

/**
 * rp_hw_queue() - A picture, its command list built, for the block.
 * @hw: the hardware layer's state
 * @p:  the picture: ctx, de, owner and retire set
 *
 * Return: 0, or -1 when the block is wedged or halted (the picture is not taken).
 */
int rp_hw_queue(struct rp_hw *hw, struct rp_picture *p)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	ObtainSemaphore(&hw->queue_lock);
	if (hw->wedged || hw->halted)
	{
		ReleaseSemaphore(&hw->queue_lock);
		return -1;
	}
	p->state = RP_PIC_QUEUED;
	p->slot = NULL;
	p->reruns = 0;
	AddTail((struct List *)&hw->queue, (struct Node *)&p->node);
	ReleaseSemaphore(&hw->queue_lock);
	Signal(hw->task, hw->sig_queue);
	return 0;
}

/**
 * rp_hw_slot_release() - A slot is free again; waiters for a quiet block are woken.
 * @hw:   the hardware layer's state, queue_lock held
 * @slot: the slot
 */
void rp_hw_slot_release(struct rp_hw *hw, struct rp_slot *slot)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	slot->picture = NULL;
	drv_wake_up_all(&hw->waitq, SysBase);
}

/**
 * rp_hw_withdraw() - An owner's pictures not yet started leave the queue (a flush or close).
 * @hw:    the hardware layer's state
 * @owner: whose
 *
 * They are retired as FAILED, through their retire hook, with the queue lock
 * not held.  One back in the queue for a phase-1 rerun still holds its slot,
 * which is released here: no phase runs in it then.  What is in a slot for a
 * running phase stays until the block is done with it: rp_hw_wait_quiet()
 * waits for that.
 */
void rp_hw_withdraw(struct rp_hw *hw, APTR owner)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	struct MinList taken;
	_NewMinList(&taken);
	ObtainSemaphore(&hw->queue_lock);
	struct rp_picture *p = (struct rp_picture *)hw->queue.mlh_Head;
	while (p->node.mln_Succ != NULL)
	{
		struct rp_picture *next = (struct rp_picture *)p->node.mln_Succ;
		if (p->owner == owner)
		{
			Remove((struct Node *)&p->node);
			if (p->slot != NULL)
			{
				rp_hw_slot_release(hw, p->slot);
				p->slot = NULL;
			}
			AddTail((struct List *)&taken, (struct Node *)&p->node);
		}
		p = next;
	}
	ReleaseSemaphore(&hw->queue_lock);
	while ((p = (struct rp_picture *)RemHead((struct List *)&taken)) != NULL)
	{
		p->state = RP_PIC_FAILED;
		p->retire(p);
	}
}

/**
 * owner_quiet() - Whether none of an owner's pictures holds a slot (drv_wait_event()'s predicate).
 * @state: the hardware layer's state
 * @owner: the owner
 *
 * Return: TRUE when quiet; called with queue_lock held.
 */
static BOOL owner_quiet(APTR state, APTR owner)
{
	struct rp_hw *hw = state;
	for (unsigned int i = 0; i < RP_SLOTS; i++)
		if (hw->slots[i].picture != NULL && hw->slots[i].picture->owner == owner)
			return FALSE;
	return TRUE;
}

/**
 * rp_hw_wait_quiet() - Wait until none of an owner's pictures is in the block.
 * @hw:         the hardware layer's state
 * @owner:      whose
 * @timeout_ms: how long at most
 *
 * Return: DRV_WAIT_OK, DRV_WAIT_TIMEOUT or DRV_WAIT_NO_RESOURCES.
 */
LONG rp_hw_wait_quiet(struct rp_hw *hw, APTR owner, ULONG timeout_ms)
{
	struct ExecBase *SysBase = hw->base->SysBase;
	ObtainSemaphore(&hw->queue_lock);
	LONG rc = drv_wait_event(&hw->waitq, SysBase, &hw->queue_lock, owner_quiet, hw, owner, timeout_ms);
	ReleaseSemaphore(&hw->queue_lock);
	return rc;
}

/**
 * rp_hw_reset_prepare() - Before a reset: the block stops writing (the reset guard's prepare).
 * @user: the hardware layer's state
 *
 * Interrupt-safe and short: nothing starts any more, the interrupt enables go
 * off, and the block's two activity lines are given a few milliseconds to
 * drop, so it writes nothing into memory the next AmigaOS reuses.  Without
 * the block's interrupts taken (block_serve()) the block runs nothing, and its
 * clock may be off: no register is touched.
 */
void rp_hw_reset_prepare(APTR user)
{
	struct rp_hw *hw = user;
	hw->halted = TRUE;
	if (!hw->ictrl_taken)
		return;
	irq_write(&hw->dev, ARG_IC_ICTRL, 0);
	u32 t0 = get_time(&hw->clock);
	while ((irq_read(&hw->dev, ARG_IC_ICTRL) & (ARG_IC_ICTRL_ACTIVE1_STATUS_SET | ARG_IC_ICTRL_ACTIVE2_STATUS_SET)) != 0 &&
	       get_time(&hw->clock) - t0 < PREPARE_WAIT_US)
		delay_us(&hw->clock, PREPARE_POLL_US);
}
