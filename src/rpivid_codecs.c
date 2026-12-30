/* SPDX-License-Identifier: GPL-2.0 */
/*
 * rpivid_codecs.c - the codec table: VCC_H265 decoding on the block, a row
 * for each bit depth, or none on a machine without the block
 * (docs/architecture.md section 5.2).
 */
#include <rpivid_private.h> /* first: __NOLIBBASE__ for the proto headers below */

#include <debug.h>
#include <emu68_features.h>
#include <memory.h>
#include <strutil.h>

#include "session.h" /* RP_DEPTH_MAIN, RP_DEPTH_MAIN10, rp_depth_format() */

/* What the block takes at one bit depth */
struct depth_limits
{
	u32 bit_depth;     /* bits a sample */
	u32 width, height; /* the largest 16:9 picture */
	u32 level;         /* H.265 level times ten: the highest it keeps up with */
};

/* A row of the codec table each */
static const struct depth_limits depths[] = {
    {RP_DEPTH_MAIN, 4096, 2304, 51},   /* within the block's 4096 each way; level 5.1: 4K at 60 */
    {RP_DEPTH_MAIN10, 4096, 2304, 51}, /* the same: the frames go out as decoded, in 10-bit columns */
};

/**
 * block_present() - Whether the device tree has the block and Emu68 can run this driver, asked once.
 * @base: the library base
 *
 * A Pi 3 has no such block, and an older Emu68 does not map a Pi 5's: the
 * table is then empty, so that videocodec.library answers that no backend
 * decodes H.265 rather than opening a session that cannot start.  Asked at
 * the frontend's first query, in its task, not in LibInit()'s Forbid().  The
 * answer is stored once, so a second caller sees either RP_BLOCK_UNKNOWN and
 * asks too, or the answer.
 *
 * Emu68 must have the cache opcodes that cache_ops.h uses.  On an Emu68 without
 * them the first cache operation would crash the machine.
 *
 * Return: TRUE with the block and the opcodes.
 */
static BOOL block_present(struct RpividBase *base)
{
	if (base->block_found == RP_BLOCK_UNKNOWN)
	{
		struct ExecBase *SysBase = base->SysBase;
		APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
		BOOL found = DeviceTreeBase != NULL && rp_block_reachable(DeviceTreeBase);
		if (found && !emu68_has_dcache_range_ops(SysBase))
		{
			Kprintf("[rpivid] this Emu68 has no cache range opcodes\n");
			found = FALSE;
		}
		base->block_found = found ? RP_BLOCK_PRESENT : RP_BLOCK_NONE;
	}
	return base->block_found == RP_BLOCK_PRESENT;
}

/**
 * codec_count() - How many rows VCB_QueryCodec() answers.
 * @base: the library base
 *
 * Return: one for each bit depth with the block, 0 without.
 */
ULONG codec_count(struct RpividBase *base)
{
	return block_present(base) ? ARRAY_SIZE(depths) : 0;
}

/**
 * codec_query() - One row of the table.
 * @base:  the library base
 * @index: the row, 0 upward
 * @info:  the caller's structure, filled as far as its Size reaches
 *
 * The block writes columns.  Where no backend converts those (a Pi 5) a session
 * opens only for a program that takes them: the library adds no other format to
 * the row (ChainOutputFormats) and refuses an open that asks for one.
 *
 * Return: 0, or VCERR_BADPARAM past the last row.
 */
LONG codec_query(struct RpividBase *base, ULONG index, struct VCCodecInfo *info)
{
	struct VCCodecInfo row;
	if (index >= codec_count(base))
		return VCERR_BADPARAM;
	memset(&row, 0, sizeof(row));
	row.Size = info->Size < sizeof(row) ? info->Size : (ULONG)sizeof(row);
	row.Codec = VCC_H265;
	row.Kind = VCK_Decoder;
	row.BitDepth = depths[index].bit_depth;
	row.MaxWidth = depths[index].width;
	row.MaxHeight = depths[index].height;
	row.MaxLevel = depths[index].level;
	row.OutputFormats = VCF_MASK(rp_depth_format(depths[index].bit_depth));
	strlcpy((char *)row.Backend, LIBRARY_NAME, sizeof(row.Backend));
	row.Priority = VCB_PRIORITY_HARDWARE;
	row.Flags = VCCF_Session;
	memcpy(info, &row, row.Size);
	return 0;
}
