/* SPDX-License-Identifier: GPL-2.0 */
/*
 * hw_locate.c - what the module takes from the device tree: the block, its
 * registers and interrupt, the clock, and the RAM the block and the VPU's ISP
 * both reach (docs/architecture.md sections 8.1 and 9).
 */
#include <rpivid_private.h>

#include <bits.h>
#include <debug.h>
#include <devtree.h>

/**
 * rp_block_node() - The block's node in the device tree.
 * @DeviceTreeBase: devicetree.resource
 *
 * Return: the node; NULL if there is none, or Emu68 keeps it for itself.
 */
APTR rp_block_node(APTR DeviceTreeBase)
{
	return DT_FindCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP_HEVC_COMPATIBLE, DT_STATUS_OKAY);
}

/**
 * rp_block_locate() - The clock, and the block's registers and interrupt.
 * @hw: the hardware layer's state, DeviceTreeBase set
 *
 * The clock comes first: the reset guard's prepare reads it once base_irq is set.
 *
 * Return: TRUE with clock, dev.base_h265, dev.base_irq and irq_interrupt set; FALSE with the cause logged.
 */
BOOL rp_block_locate(struct rp_hw *hw)
{
	APTR DeviceTreeBase = hw->DeviceTreeBase;
	if (!DT_GetClock(DeviceTreeBase, &hw->clock))
	{
		Kprintf("[rpivid] no clock in the device tree\n");
		return FALSE;
	}
	APTR node = rp_block_node(DeviceTreeBase);
	if (node == NULL)
	{
		Kprintf("[rpivid] no " RP_HEVC_COMPATIBLE " in the device tree\n");
		return FALSE;
	}
	const BOOL interrupt = DT_ResolveInterrupt(DeviceTreeBase, node, 0, &hw->irq_interrupt);
	hw->dev.base_h265 = DT_GetBaseAddressVirtual(DeviceTreeBase, node, 0);
	hw->dev.base_irq = DT_GetBaseAddressVirtual(DeviceTreeBase, node, 1);
	if (hw->dev.base_h265 == NULL || hw->dev.base_irq == NULL || !interrupt)
	{
		Kprintf("[rpivid] the node has no usable reg or interrupts\n");
		hw->dev.base_irq = NULL; /* the reset guard's prepare then touches nothing */
		return FALSE;
	}
	return TRUE;
}

/**
 * device_reach() - Keep of the RAM what one device reaches.
 * @dma:            the RAM's blocks; those the device does not reach whole are dropped
 * @DeviceTreeBase: devicetree.resource
 * @node:           the device's node
 * @window:         where it reaches RAM, filled in
 *
 * Return: TRUE with at least one block left.
 */
static BOOL device_reach(struct dma_mem_ctx *dma, APTR DeviceTreeBase, APTR node, struct dt_dma_window *window)
{
	return node != NULL && dma_mem_find_window(dma, DeviceTreeBase, node, DMA_BUS_32BIT, window) &&
	       dma_mem_limit(dma, window, DMA_BUS_32BIT);
}

/**
 * rp_reach_find() - The RAM that the VPU's ISP and the block both reach.
 * @base:           the library base, dma_ctx holding all of Emu68's RAM
 * @DeviceTreeBase: devicetree.resource
 *
 * The ISP is a part of the VPU, which reaches RAM through the bus of its own
 * node: on a Pi 4 the lowest GiB.  The block is on another bus and reaches all
 * of it.  A picture is written by the one and read by the other.
 *
 * Return: TRUE with base->reach set and dma_ctx cut to it; FALSE with the cause logged.
 */
BOOL rp_reach_find(struct RpividBase *base, APTR DeviceTreeBase)
{
	struct dt_dma_window vpu, block;
	APTR vpu_node = DT_FindCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP_VPU_COMPATIBLE, DT_STATUS_OKAY);
	if (!device_reach(&base->dma_ctx, DeviceTreeBase, vpu_node, &vpu) ||
	    !device_reach(&base->dma_ctx, DeviceTreeBase, rp_block_node(DeviceTreeBase), &block))
	{
		Kprintf("[rpivid] no Fast RAM within the ISP's and the block's reach\n");
		return FALSE;
	}
	base->reach.start = umax(vpu.start, block.start);
	base->reach.end = umin(vpu.end, block.end);
	base->reach.offset = block.offset;
	return TRUE;
}

/**
 * rp_reach_covers() - Whether the ISP and the block reach a whole piece of memory.
 * @base:  the library base, the reach found
 * @start: its address
 * @size:  its bytes
 *
 * The reach's end is taken as the room left, so that a piece near the top of
 * memory cannot wrap past the test.
 *
 * Return: TRUE if they do.
 */
BOOL rp_reach_covers(const struct RpividBase *base, ULONG start, ULONG size)
{
	const struct dt_dma_window *reach = &base->reach;
	return start >= reach->start && start < reach->end && size <= reach->end - start;
}
