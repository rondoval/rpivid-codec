/* SPDX-License-Identifier: GPL-2.0 */
/*
 * hw_locate.c - what the module takes from the device tree: the block, its
 * registers, interrupt and IOMMU, the clock, and the RAM the block and the
 * VPU's ISP both reach (docs/architecture.md sections 8.1 and 9).
 */
#include <rpivid_private.h>

#include <bits.h>
#include <debug.h>
#include <devtree.h>

/**
 * block_node() - The block's node in the device tree.
 * @DeviceTreeBase: devicetree.resource
 *
 * Return: the node; NULL if there is none, or Emu68 keeps it for itself.
 */
static APTR block_node(APTR DeviceTreeBase)
{
	APTR node = CDT_FindKeyByCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP_HEVC_PI4, DT_STATUS_OKAY);
	if (node == NULL)
		node = CDT_FindKeyByCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP_HEVC_PI5, DT_STATUS_OKAY);
	return node;
}

/**
 * rp_block_reachable() - Whether there is a block whose registers the 68k can reach.
 * @DeviceTreeBase: devicetree.resource
 *
 * A tree can have the node without an address the 68k could use, when Emu68
 * does not map the bus it is on.
 *
 * Return: TRUE if there is one.
 */
BOOL rp_block_reachable(APTR DeviceTreeBase)
{
	APTR node = block_node(DeviceTreeBase);
	return node != NULL && CDT_GetRegAddress(DeviceTreeBase, node, 0) != NULL &&
	       CDT_GetRegAddress(DeviceTreeBase, node, 1) != NULL;
}

/**
 * vpu_node() - The VideoCore's node, whose ISP reads the block's frames.
 * @DeviceTreeBase: devicetree.resource
 *
 * Return: the node; NULL if there is none, or Emu68 keeps it for itself.
 */
static APTR vpu_node(APTR DeviceTreeBase)
{
	return CDT_FindKeyByCompatible(DeviceTreeBase, NULL, (CONST_STRPTR)RP_VPU_COMPATIBLE, DT_STATUS_OKAY);
}

/**
 * iommu_locate() - The registers of the IOMMU between the block and the memory.
 * @DeviceTreeBase: devicetree.resource
 * @node:           the block's node
 * @registers:      where they go; NULL when there is no IOMMU
 *
 * Return: TRUE with the answer; FALSE if there is one whose registers are unknown.
 */
static BOOL iommu_locate(APTR DeviceTreeBase, APTR node, volatile u32 **registers)
{
	*registers = NULL;
	if (DT_FindProperty(node, (CONST_STRPTR) "iommus") == NULL)
		return TRUE;
	struct dt_reference iommu;
	if (CDT_GetReference(DeviceTreeBase, node, "iommus", "#iommu-cells", 0, &iommu) &&
	    CDT_IsCompatible(DeviceTreeBase, iommu.key, (CONST_STRPTR)RP_IOMMU_COMPATIBLE))
		*registers = CDT_GetRegAddress(DeviceTreeBase, iommu.key, 0);
	return *registers != NULL;
}

/**
 * rp_block_locate() - The clock, the block's registers and interrupt, and its IOMMU.
 * @hw: the hardware layer's state, DeviceTreeBase set
 *
 * Return: TRUE with clock, dev.base_h265, dev.base_irq, irq_interrupt and iommu set; FALSE with the cause logged.
 */
BOOL rp_block_locate(struct rp_hw *hw)
{
	APTR DeviceTreeBase = hw->DeviceTreeBase;
	if (!CDT_GetClock(DeviceTreeBase, &hw->clock))
	{
		Kprintf("[rpivid] no clock in the device tree\n");
		return FALSE;
	}
	APTR node = block_node(DeviceTreeBase);
	if (node == NULL)
	{
		Kprintf("[rpivid] no HEVC block in the device tree\n");
		return FALSE;
	}
	const BOOL interrupt = CDT_GetInterrupt(DeviceTreeBase, node, 0, &hw->irq_interrupt);
	hw->dev.base_h265 = CDT_GetRegAddress(DeviceTreeBase, node, 0);
	hw->dev.base_irq = CDT_GetRegAddress(DeviceTreeBase, node, 1);
	if (hw->dev.base_h265 == NULL || hw->dev.base_irq == NULL || !interrupt)
	{
		Kprintf("[rpivid] the node has no usable reg or interrupts\n");
		return FALSE;
	}
	if (!iommu_locate(DeviceTreeBase, node, &hw->iommu))
	{
		Kprintf("[rpivid] the block is behind an IOMMU whose registers are unknown\n");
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
 * rp_reach_find() - The RAM that the block and the VPU's ISP both reach.
 * @base:           the library base, dma_ctx holding all of Emu68's RAM
 * @DeviceTreeBase: devicetree.resource
 *
 * The ISP is a part of the VPU, which reaches RAM through the bus of its own
 * node: on a Pi 4 the lowest GiB.  The block is on another bus and reaches all
 * of it.  A picture is written by the one and read by the other.  Without an
 * ISP (a Pi 5) the block's reach is all that counts.
 *
 * Return: TRUE with base->reach set and dma_ctx cut to it; FALSE with the cause logged.
 */
BOOL rp_reach_find(struct RpividBase *base, APTR DeviceTreeBase)
{
	struct dma_mem_ctx *ram = &base->dma_ctx;
	struct dt_dma_window isp = DT_DMA_WINDOW_ALL; /* without an ISP nothing limits the RAM but the block */
	struct dt_dma_window block;

	/* The ISP first: the block's window is then looked for in the RAM that is left */
	APTR vpu = vpu_node(DeviceTreeBase);
	if (vpu != NULL && !device_reach(ram, DeviceTreeBase, vpu, &isp))
	{
		Kprintf("[rpivid] no Fast RAM within the ISP's reach\n");
		return FALSE;
	}
	if (!device_reach(ram, DeviceTreeBase, block_node(DeviceTreeBase), &block))
	{
		Kprintf("[rpivid] no Fast RAM within the block's reach\n");
		return FALSE;
	}

	/* What both reach.  The offset makes the addresses given to the block, so it is the block's */
	base->reach.start = umax(isp.start, block.start);
	base->reach.end = umin(isp.end, block.end);
	base->reach.offset = block.offset;
	return TRUE;
}

/**
 * rp_reach_covers() - Whether the block and the ISP reach a whole piece of memory.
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
