/* SPDX-License-Identifier: GPL-2.0 */
/*
 * hw_clock.c - the block's clock, which the firmware switches: every request
 * goes through mailbox.resource, and only a state read from the firmware
 * counts (docs/architecture.md section 8.1).
 */
#include <rpivid_private.h> /* first: __NOLIBBASE__ for the proto header below */
#include <proto/mailbox.h>

#include <debug.h>

#define CLOCK_STATE_ON 1u                  /* a clock's state: bit 0, it runs */
#define CLOCK_STATE_ABSENT 2u              /* bit 1, no such clock; no answer sets every bit, so this one too */
#define TAG_GET_MAX_CLOCK_RATE 0x00030004u /* the firmware's property tag: a clock's highest rate */
#define MAILBOX_REQUEST 0u                 /* a property message's code as sent: a request */
#define MAILBOX_OK 0x80000000u             /* its code as answered: the request was understood */
#define TAG_RESPONSE 0x80000000u           /* a tag's length word as answered: bit 31 set, the tag answered */
#define MAILBOX_END_TAG 0u                 /* the tag that ends a message */

/* The words of the property message that asks for a clock's highest rate: one tag, the clock in, the rate out */
enum max_rate_word : u8
{
	MSG_SIZE,    /* the message's bytes */
	MSG_CODE,    /* MAILBOX_REQUEST; MAILBOX_OK when answered */
	TAG_ID,      /* TAG_GET_MAX_CLOCK_RATE */
	TAG_BUFFER,  /* the tag's value buffer in bytes: the clock and the rate */
	TAG_LENGTH,  /* the request's bytes, the clock; answered, TAG_RESPONSE with the answer's bytes */
	VALUE_CLOCK, /* the clock id */
	VALUE_RATE,  /* the rate, in Hz, answered */
	MSG_END,     /* MAILBOX_END_TAG */
	MSG_WORDS,   /* the message's length in words */
};

/**
 * max_clock_rate() - The highest rate the firmware allows for the block's clock.
 * @MailboxBase: mailbox.resource
 *
 * The resource has a call for it only from version 1.3, so the property
 * message is built here: that works with every version.
 *
 * Return: the rate in Hz, 0 if the firmware did not answer the message and its tag.
 */
static ULONG max_clock_rate(APTR MailboxBase)
{
	ULONG command[MSG_WORDS] = {
	    [MSG_SIZE] = sizeof(command),
	    [MSG_CODE] = MAILBOX_REQUEST,
	    [TAG_ID] = TAG_GET_MAX_CLOCK_RATE,
	    [TAG_BUFFER] = (VALUE_RATE - VALUE_CLOCK + 1) * sizeof(ULONG),
	    [TAG_LENGTH] = sizeof(command[VALUE_CLOCK]),
	    [VALUE_CLOCK] = RP_HEVC_CLOCK,
	    [MSG_END] = MAILBOX_END_TAG,
	};
	MB_RawCommand(command);
	const BOOL answered = command[MSG_CODE] == MAILBOX_OK && (command[TAG_LENGTH] & TAG_RESPONSE) != 0;
	return answered ? command[VALUE_RATE] : 0;
}

/**
 * clock_runs() - Whether an answered state is that of a clock that runs.
 * @state: the firmware's answer
 *
 * Return: TRUE if the clock exists and is on.
 */
static BOOL clock_runs(ULONG state)
{
	return (state & (CLOCK_STATE_ON | CLOCK_STATE_ABSENT)) == CLOCK_STATE_ON;
}

/**
 * rp_clock_on() - The block's clock on, at the firmware's highest rate.
 * @hw: the hardware layer's state, the block claimed
 *
 * A register of a block without its clock may never answer, and the 68k
 * would stop there.  So the block counts as clocked only when the firmware
 * says so.  What MB_SetClockState() returns does not say it: before 1.3 that
 * is the state asked for if the firmware ignored the request.  So the state
 * is read again.
 *
 * The rate comes first: a Pi 5's firmware calls a clock off while it is set to
 * its lowest rate, even right after it was switched on.  A rate that cannot be
 * set costs only speed on a Pi 4; on a Pi 5 the clock then counts as off.
 *
 * Return: TRUE with the clock on; FALSE with the cause logged.
 */
BOOL rp_clock_on(struct rp_hw *hw)
{
	APTR MailboxBase = hw->MailboxBase;
	ULONG state = MB_GetClockState(RP_HEVC_CLOCK);
	if ((state & CLOCK_STATE_ABSENT) != 0) /* no such clock, or no answer */
	{
		Kprintf("[rpivid] the firmware does not answer for clock %ld, or has none (state %08lx)\n", (ULONG)RP_HEVC_CLOCK,
		        state);
		return FALSE;
	}

	/* before the state is read again: at its lowest rate a Pi 5's clock counts as off */
	const ULONG rate = max_clock_rate(MailboxBase);
	if (rate != 0)
		(void)MB_SetClockRate(RP_HEVC_CLOCK, rate);

	if ((state & CLOCK_STATE_ON) != 0)
		return TRUE;

	hw->clock_switched_on = TRUE; /* before the request: without an answer it may be on too */
	(void)MB_SetClockState(RP_HEVC_CLOCK, CLOCK_STATE_ON);
	state = MB_GetClockState(RP_HEVC_CLOCK);
	if (!clock_runs(state))
	{
		Kprintf("[rpivid] clock %ld does not run (state %08lx)\n", (ULONG)RP_HEVC_CLOCK, state);
		return FALSE;
	}
	return TRUE;
}

/**
 * rp_clock_off() - The clock off again, if rp_clock_on() switched it on.
 * @hw: the hardware layer's state; nothing touches the block's registers any more
 */
void rp_clock_off(struct rp_hw *hw)
{
	APTR MailboxBase = hw->MailboxBase;
	if (!hw->clock_switched_on)
		return;
	(void)MB_SetClockState(RP_HEVC_CLOCK, 0);
	hw->clock_switched_on = FALSE;
}
