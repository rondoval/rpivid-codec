/* SPDX-License-Identifier: GPL-2.0 */
/*
 * hardware.c - the logic tier's program for the block's bring-up and
 * take-down (developer-guide.md section 4.3): hw.c and hw_clock.c over
 * a model of the firmware's mailbox and of the registers. It goes as far as
 * the interrupt library, which this program does not have: so each bring-up fails in
 * the end, and shows how far it got and what it left.
 *
 *     LogicHardware <step>...
 *
 * Each step, then the state after it as step.N.*:
 *
 *     resource=<n>     mailbox.resource is 1.<n>; before 1.3 it does not say that the firmware ignored a request
 *     clock=<state>    the clock as the firmware has it: 1 on, 0 off, 2 no such clock
 *     floor            the firmware calls the clock off until a rate is set, as a Pi 5's does at the lowest one
 *     answers=<count>  the firmware answers only that many more requests
 *     refuses=<n>      it does not answer request <n>, counted from 1
 *     untagged         it answers each message, but not the request in it: it does not know that one
 *     stuck            the clock does not come on when asked
 *     dead             from now on a register reads as all ones while the clock is off
 *     iommu=<ctrl>     the block is behind an IOMMU whose control register reads this
 *     version=<value>  the block's version register
 *     ictrl=<value>    the block's interrupt control register
 *     reset_at=<n>     the reset guard's prepare runs in the middle of request <n>, as a reset may come at any time
 *     up               rp_hw_up(); whether it came to serving the interrupts, and their register then
 *     reset            rp_hw_reset_prepare()
 */

#include "src/hw/hw_clock.c"
#include "src/hw/hw.c"

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#define HEVC_CLOCK 11u
#define MAX_RATE 910000000u
#define FAILED 0xffffffffu    /* what the calls return without an answer */
#define ANSWERS_ALL 1000u
#define MAILBOX_SLOTS 6u      /* up to MB_SetClockState(), -36: every resource has these */
#define MAILBOX_NEWEST 3u     /* 1.3: it checks the firmware's answer */
#define REGISTERS 64u         /* words; more than RPI_VERSION's */

/* The LVOs modelled: exec's from the NDK's lvo/exec_lib.i, the mailbox's from mailbox_lib.sfd. */
enum hardware_lvo : LONG
{
	LVO_OPEN_RESOURCE = -498,
	LVO_OPEN_LIBRARY = -552,
	LVO_RAW_COMMAND = -6,
	LVO_SET_CLOCK_RATE = -24,
	LVO_GET_CLOCK_STATE = -30,
	LVO_SET_CLOCK_STATE = -36,
};

static struct Library *mailbox;
static struct
{
	ULONG clock;    /* the clock's state */
	ULONG rate;     /* its rate; 0 until one is set */
	BOOL floor;     /* off is what it says of the clock until a rate is set */
	ULONG answers;  /* requests it still answers */
	ULONG refuses;  /* the request it does not answer; 0 for none */
	BOOL untagged;  /* it answers the message, but not the tag in it */
	BOOL stuck;     /* the clock does not come on */
	ULONG requests; /* requests that came */
	ULONG reset_at; /* the request during which a reset comes; 0 for none */
} firmware = {.answers = ANSWERS_ALL};
static u32 block_registers[REGISTERS];
static u32 interrupt_register;
static u32 iommu_registers[REGISTERS];
static BOOL has_iommu;
static ULONG version = HEVC_D_VERSION; /* the version register's value */
static ULONG iommu_ctrl;               /* the IOMMU's control register's value */
static BOOL dead_unclocked;            /* neither can be read while the clock is off */
static struct RpividBase library;
static BOOL served;        /* the bring-up came to the interrupt library */
static ULONG served_ictrl; /* the interrupt control register then */

/**
 * clock_state() - The clock's state as the firmware tells it.
 *
 * Return: the state.
 */
static ULONG clock_state(void)
{
	return firmware.floor && firmware.rate == 0 ? firmware.clock & ~1u : firmware.clock;
}

/**
 * registers_set() - The version register and the IOMMU's, as they read with the clock in its present state.
 *
 * With the step "dead" both are all ones while the clock is off: a version the
 * module does not know and an IOMMU that translates.  So a bring-up that reads
 * one before the clock runs fails.  The real register may stop the 68k then.
 */
static void registers_set(void)
{
	const BOOL readable = clock_state() == 1 || !dead_unclocked;
	mmio_write32(readable ? version : ~0u, &block_registers[RPI_VERSION / sizeof(u32)]);
	mmio_write32(readable ? iommu_ctrl : ~0u, &iommu_registers[0]);
}

/**
 * firmware_answers() - A request about a clock comes to the firmware.
 * @clock:  the clock
 * @sent:   the value sent with it
 * @result: set to what the resource's call returns when there is no answer
 *
 * Return: TRUE if the firmware answers it.
 */
static BOOL firmware_answers(ULONG clock, ULONG sent, ULONG *result)
{
	firmware.requests++;
	if (firmware.requests == firmware.reset_at)
		rp_hw_reset_prepare(&library.hw);
	*result = FAILED;
	if (firmware.answers == 0 || firmware.requests == firmware.refuses || clock != HEVC_CLOCK)
		return FALSE;
	firmware.answers--;
	if (firmware.untagged && mailbox->lib_Revision < MAILBOX_NEWEST)
		*result = sent;
	return !firmware.untagged;
}

/**
 * stub_get_clock_state() - MB_GetClockState().
 * @clock: the clock
 *
 * Return: its state.
 */
static ULONG stub_get_clock_state(ULONG clock asm("d0"))
{
	ULONG result;
	return firmware_answers(clock, 0, &result) ? clock_state() : result;
}

/**
 * stub_set_clock_state() - MB_SetClockState().
 * @clock: the clock
 * @state: the state asked for
 *
 * Return: the state after it.
 */
static ULONG stub_set_clock_state(ULONG clock asm("d0"), ULONG state asm("d1"))
{
	ULONG result;
	if (!firmware_answers(clock, state, &result))
		return result;
	if (!firmware.stuck)
		firmware.clock = state & 1u;
	registers_set();
	return clock_state();
}

/**
 * stub_set_clock_rate() - MB_SetClockRate().
 * @clock: the clock
 * @rate:  the rate asked for
 *
 * Return: the rate after it.
 */
static ULONG stub_set_clock_rate(ULONG clock asm("d0"), ULONG rate asm("d1"))
{
	ULONG result;
	if (!firmware_answers(clock, rate, &result))
		return result;
	firmware.rate = rate;
	registers_set();
	return rate;
}

/**
 * stub_raw_command() - MB_RawCommand(): only the question for a clock's highest rate is answered.
 * @command: the property message, the answer written into it
 */
static void stub_raw_command(ULONG *command asm("a0"))
{
	ULONG result;
	const BOOL known = command[TAG_ID] == TAG_GET_MAX_CLOCK_RATE && command[MSG_SIZE] == MSG_WORDS * sizeof(ULONG);
	if (firmware_answers(command[VALUE_CLOCK], 0, &result) && known)
	{
		command[TAG_LENGTH] = TAG_RESPONSE | command[TAG_BUFFER];
		command[VALUE_RATE] = MAX_RATE;
		command[MSG_CODE] = MAILBOX_OK;
	}
	else if (firmware.untagged)
		command[MSG_CODE] = MAILBOX_OK; /* the message is answered, the tag in it is not */
	else
		command[MSG_SIZE] = FAILED;
}

/**
 * stub_open_resource() - OpenResource(): the mailbox, which also stands for the device tree nobody reads here.
 *
 * Return: the mailbox.
 */
static APTR stub_open_resource(void)
{
	return mailbox;
}

/**
 * stub_open_library() - OpenLibrary() of interrupt.library and then of gic400.library, neither of which is
 * there: the bring-up came this far.
 *
 * Return: NULL.
 */
static APTR stub_open_library(void)
{
	served = TRUE;
	served_ictrl = mmio_read32(&interrupt_register);
	return NULL;
}

/**
 * rp_block_locate() - Stand-in for hw_locate.c's: the registers of this program.
 * @hw: the hardware layer's state
 *
 * Return: TRUE.
 */
BOOL rp_block_locate(struct rp_hw *hw)
{
	hw->dev.base_h265 = block_registers;
	hw->dev.base_irq = &interrupt_register;
	hw->iommu = has_iommu ? iommu_registers : NULL;
	return TRUE;
}

/**
 * rp_reach_find() - Stand-in for hw_locate.c's: the pool is there already, so nobody asks.
 * @base:           the library base
 * @DeviceTreeBase: devicetree.resource
 *
 * Return: FALSE.
 */
BOOL rp_reach_find(struct RpividBase *base, APTR DeviceTreeBase)
{
	(void)base;
	(void)DeviceTreeBase;
	return FALSE;
}

/**
 * rp_hw_task() - Stand-in for the decode task, which is never started here.
 * @hw:     the hardware layer's state
 * @parent: who starts it
 */
void rp_hw_task(struct rp_hw *hw, struct Task *parent)
{
	(void)hw;
	(void)parent;
}

/**
 * rp_hw_isr() - Stand-in for the interrupt server, which is never added here.
 * @SysBase: exec
 * @d:       its data
 * @irq:     the interrupt
 *
 * Return: 0.
 */
ULONG rp_hw_isr(struct ExecBase *SysBase asm("a6"), struct rp_isr_data *d asm("a1"), ULONG irq asm("d0"))
{
	(void)SysBase;
	(void)d;
	(void)irq;
	return 0;
}

/**
 * step_resource() - Which mailbox.resource it is.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: its revision
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_resource(void *context, const char *prefix, const char *operands)
{
	ULONG revision;
	(void)context;
	(void)prefix;
	if (!logic_numbers(operands, &revision, 1))
		return FALSE;
	mailbox->lib_Revision = (UWORD)revision;
	return TRUE;
}

/**
 * step_clock() - The clock's state at the firmware.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: the state
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_clock(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	if (!logic_numbers(operands, &firmware.clock, 1))
		return FALSE;
	registers_set();
	return TRUE;
}

/**
 * step_floor() - The clock is at its lowest rate, and the firmware calls it off for that.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_floor(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	firmware.floor = TRUE;
	registers_set();
	return operands == NULL;
}

/**
 * step_refuses() - The firmware does not answer one request.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: which one, counted from 1
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_refuses(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	return logic_numbers(operands, &firmware.refuses, 1);
}

/**
 * step_answers() - How many more requests the firmware answers.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: the count
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_answers(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	return logic_numbers(operands, &firmware.answers, 1);
}

/**
 * step_untagged() - The firmware does not know the requests.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_untagged(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	firmware.untagged = TRUE;
	return operands == NULL;
}

/**
 * step_stuck() - The clock will not come on.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_stuck(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	firmware.stuck = TRUE;
	return operands == NULL;
}

/**
 * step_dead() - No register can be read while the clock is off.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_dead(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	dead_unclocked = TRUE;
	registers_set();
	return operands == NULL;
}

/**
 * step_iommu() - Put the block behind an IOMMU.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: its control register
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_iommu(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	if (!logic_numbers(operands, &iommu_ctrl, 1))
		return FALSE;
	has_iommu = TRUE;
	registers_set();
	return TRUE;
}

/**
 * step_version() - Set the block's version register.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: the version
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_version(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	if (!logic_numbers(operands, &version, 1))
		return FALSE;
	registers_set();
	return TRUE;
}

/**
 * step_ictrl() - Set the block's interrupt control register.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: its value
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_ictrl(void *context, const char *prefix, const char *operands)
{
	ULONG value;
	(void)context;
	(void)prefix;
	if (!logic_numbers(operands, &value, 1))
		return FALSE;
	mmio_write32(value, &interrupt_register);
	return TRUE;
}

/**
 * step_reset_at() - A reset comes during a request to the firmware.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: which one, counted from 1
 *
 * Return: FALSE for an operand that is no number.
 */
static BOOL step_reset_at(void *context, const char *prefix, const char *operands)
{
	(void)context;
	(void)prefix;
	return logic_numbers(operands, &firmware.reset_at, 1);
}

/**
 * step_up() - Bring the block up; without an interrupt library it goes down again.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_up(void *context, const char *prefix, const char *operands)
{
	struct RpividBase *base = context;
	char key[LOGIC_KEY_TEXT];
	served = FALSE;
	served_ictrl = 0;
	const int rc = rp_hw_up(&base->hw, base);
	logic_print_flag(prefix, ".up", rc == 0);
	logic_print_flag(prefix, ".served", served);
	logic_key(key, prefix, ".served_ictrl");
	kv_hex(key, served_ictrl);
	return operands == NULL;
}

/**
 * step_reset() - The reset guard's prepare.
 * @context:  the library base
 * @prefix:   the step's prefix
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_reset(void *context, const char *prefix, const char *operands)
{
	struct RpividBase *base = context;
	(void)prefix;
	rp_hw_reset_prepare(&base->hw);
	return operands == NULL;
}

/**
 * print_state() - After each step: the firmware's clock, the interrupt register, the claim.
 * @context: the library base
 * @prefix:  the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
	const struct RpividBase *base = context;
	char key[LOGIC_KEY_TEXT];
	logic_print_number(prefix, ".clock", firmware.clock);
	logic_print_number(prefix, ".rate", firmware.rate);
	logic_print_number(prefix, ".requests", firmware.requests);
	logic_key(key, prefix, ".ictrl");
	kv_hex(key, mmio_read32(&interrupt_register));
	logic_print_flag(prefix, ".claimed", base->hw.claimed);
	logic_key(key, prefix, ".forbids");
	kv_num(key, logic_forbids());
}

static const struct FakeFunction library_functions[] = {
    {LVO_OPEN_RESOURCE, (APTR)stub_open_resource},
    {LVO_OPEN_LIBRARY, (APTR)stub_open_library},
};

static const struct FakeFunction mailbox_functions[] = {
    {LVO_RAW_COMMAND, (APTR)stub_raw_command},
    {LVO_SET_CLOCK_RATE, (APTR)stub_set_clock_rate},
    {LVO_GET_CLOCK_STATE, (APTR)stub_get_clock_state},
    {LVO_SET_CLOCK_STATE, (APTR)stub_set_clock_state},
};

static const struct LogicStep steps[] = {
    {"clock", step_clock}, {"answers", step_answers}, {"untagged", step_untagged}, {"stuck", step_stuck},
    {"dead", step_dead},   {"iommu", step_iommu},     {"version", step_version},   {"ictrl", step_ictrl},
    {"up", step_up},       {"reset", step_reset},     {"reset_at", step_reset_at},
    {"resource", step_resource}, {"floor", step_floor}, {"refuses", step_refuses},
};

static const struct LogicProgram program = {"hardware", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Make each step.
 * @argc: the argument count
 * @argv: the steps
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
	library.SysBase = logic_exec();
	fake_library_model((struct Library *)library.SysBase, library_functions, LOGIC_COUNT_OF(library_functions));
	mailbox = fake_library_create("mailbox.resource", MAILBOX_SLOTS, sizeof(struct Library), NULL, mailbox_functions,
	                              LOGIC_COUNT_OF(mailbox_functions));
	mailbox->lib_Version = 1;
	mailbox->lib_Revision = MAILBOX_NEWEST;
	library.dma_ctx = (struct dma_mem_ctx){.sysBase = library.SysBase, .count = 1}; /* a pool nothing is taken from */
	library.pool = dma_pool_create(&library.dma_ctx);
	registers_set();
	return logic_main(&program, &library, argc, argv);
}
