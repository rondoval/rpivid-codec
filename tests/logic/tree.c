/* SPDX-License-Identifier: GPL-2.0 */
/*
 * tree.c - the logic tier's program for what the backend takes from the
 * device tree (developer-guide.md section 4.3): hw_locate.c, and the codec
 * table of rpivid_codecs.c, over a tree the harness serves.
 *
 *     LogicTree tree=<file> <step>...
 *
 * Each step, then the state after it as step.N.*:
 *
 *     tree=<file>            the blob to serve. Always the first step.
 *     ram=<start>,<end>      one more block of Emu68's RAM, as dma_mem_init() finds them
 *     rows                   codec_count()
 *     locate                 rp_block_locate()
 *     reach                  rp_reach_find()
 *     covers=<addr>,<bytes>  rp_reach_covers(): whether a frame there may be imported
 *     bus=<addr>             the address the block gets for this one
 */

#include "src/hw/hw_locate.c"
#include "src/rpivid_codecs.c"

#include <emu68test/kv.h>
#include <emu68test/logic.h>

static struct Library *tree; /* devicetree.resource with the blob; NULL before the first step */

/**
 * print_hex() - Print a number of the step as hex.
 * @prefix: the step's prefix
 * @name:   the fact's name, with its dot
 * @value:  the number
 */
static void print_hex(const char *prefix, const char *name, ULONG value)
{
	char key[LOGIC_KEY_TEXT];
	logic_key(key, prefix, "%s", name);
	kv_hex(key, value);
}

/**
 * step_tree() - Serve a blob.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: the file
 *
 * Return: FALSE for a file that is no tree.
 */
static BOOL step_tree(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	tree = operands != NULL ? logic_devicetree_file(operands) : NULL;
	return tree != NULL;
}

/**
 * step_ram() - Add a block of RAM.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: its start and its end, exclusive
 *
 * Return: FALSE for operands that are not two numbers, or one block too many.
 */
static BOOL step_ram(void *context, const char *prefix, const char *operands)
{
	struct RpividBase *base = context;
	struct dma_mem_ctx *dma = &base->dma_ctx;
	ULONG block[2];
	(void)prefix;
	if (!logic_numbers(operands, block, LOGIC_COUNT_OF(block)) || dma->count == DMA_MEM_MAX_REGIONS)
		return FALSE;
	dma->regions[dma->count++] = (struct dma_mem_region){.start = block[0], .end = block[1]};
	return TRUE;
}

/**
 * step_rows() - Count the codec table's rows.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_rows(void *context, const char *prefix, const char *operands)
{
	logic_print_number(prefix, ".rows", codec_count(context));
	return operands == NULL;
}

/**
 * step_locate() - Find the block and the clock, and print what was found.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands, or without a tree.
 */
static BOOL step_locate(void *context, const char *prefix, const char *operands)
{
	struct RpividBase *base = context;
	struct rp_hw *hw = &base->hw;
	if (operands != NULL || tree == NULL)
		return FALSE;
	hw->DeviceTreeBase = tree;
	const BOOL found = rp_block_locate(hw);
	logic_print_flag(prefix, ".found", found);
	if (!found)
		return TRUE;
	print_hex(prefix, ".registers", (ULONG)hw->dev.base_h265);
	print_hex(prefix, ".intc", (ULONG)hw->dev.base_irq);
	print_hex(prefix, ".iommu", (ULONG)hw->iommu);
	print_hex(prefix, ".clock", (ULONG)hw->clock.count);
	/* The number at the GIC, which is what gic400.library takes */
	logic_print_number(prefix, ".irq", (ULONG)CDT_GetGicNumber(tree, &hw->irq_interrupt));
	return TRUE;
}

/**
 * step_reach() - Find the RAM the block and the ISP reach, and print it with the blocks left.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands, or without a tree.
 */
static BOOL step_reach(void *context, const char *prefix, const char *operands)
{
	struct RpividBase *base = context;
	if (operands != NULL || tree == NULL)
		return FALSE;
	const BOOL found = rp_reach_find(base, tree);
	logic_print_flag(prefix, ".found", found);
	if (!found)
		return TRUE;
	print_hex(prefix, ".start", base->reach.start);
	print_hex(prefix, ".end", base->reach.end);
	for (u32 i = 0; i < base->dma_ctx.count; i++)
	{
		char key[LOGIC_KEY_TEXT];
		logic_key(key, prefix, ".ram.%lu.start", (unsigned long)i);
		kv_hex(key, base->dma_ctx.regions[i].start);
		logic_key(key, prefix, ".ram.%lu.end", (unsigned long)i);
		kv_hex(key, base->dma_ctx.regions[i].end);
	}
	return TRUE;
}

/**
 * step_covers() - Ask whether a frame of the client's would be taken.
 * @context:  the library base, the reach found
 * @prefix:   the step's prefix
 * @operands: the frame's address and its bytes
 *
 * Return: FALSE for operands that are not two numbers.
 */
static BOOL step_covers(void *context, const char *prefix, const char *operands)
{
	ULONG frame[2];
	if (!logic_numbers(operands, frame, LOGIC_COUNT_OF(frame)))
		return FALSE;
	logic_print_flag(prefix, ".covers", rp_reach_covers(context, frame[0], frame[1]));
	return TRUE;
}

/**
 * step_bus() - Print the address the block gets for one of the 68k's.
 * @context:  the library base, the reach found
 * @prefix:   the step's prefix
 * @operands: the address
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_bus(void *context, const char *prefix, const char *operands)
{
	const struct RpividBase *base = context;
	const struct hevc_d_dev dev = {.dma_offset = (u32)base->reach.offset};
	ULONG address;
	if (!logic_numbers(operands, &address, 1))
		return FALSE;
	print_hex(prefix, ".bus", hwbuf_bus(&dev, (APTR)address));
	return TRUE;
}

/**
 * print_state() - After each step: nothing but the balance of Forbid().
 * @context: the library base
 * @prefix:  the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
	char key[LOGIC_KEY_TEXT];
	(void)context;
	logic_key(key, prefix, ".forbids");
	kv_num(key, logic_forbids());
}

static const struct LogicStep steps[] = {
    {"tree", step_tree},   {"ram", step_ram},       {"rows", step_rows}, {"locate", step_locate},
    {"reach", step_reach}, {"covers", step_covers}, {"bus", step_bus},
};

static const struct LogicProgram program = {"tree", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Make each step.
 * @argc: the argument count
 * @argv: the steps
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
	static struct RpividBase base;
	base.SysBase = logic_exec();
	base.block_found = RP_BLOCK_UNKNOWN;
	return logic_main(&program, &base, argc, argv);
}
