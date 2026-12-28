# SPDX-License-Identifier: GPL-2.0
"""The block's bring-up and take-down (hw.c and hw_clock.c, under vamos, over a model of the firmware and the
registers). A register of a block without its clock may stop the 68k for good, and an IOMMU that translates would send
the pictures anywhere: so nothing is touched before the firmware says the clock runs, and nothing decodes behind such an
IOMMU. The interrupt control register shows a write: it is 0 as the program starts, never 0 once the block was brought
up, and the reset guard writes 0. The step "dead" shows a read."""
from __future__ import annotations

import pytest

pytestmark = pytest.mark.logic

MAX_RATE = "910000000"
ENABLED = 0x44          # the enables of its two activity interrupts (hevc_d_hw.h)
FOUND = 0x00444444      # the interrupt control register as a Pi 5 starts


@pytest.fixture(params=[3, 2], ids=["resource-1.3", "resource-1.2"])
def resource(request) -> int:
    """The revision of mailbox.resource. One of an older Emu68 returns the value sent when the firmware ignored the
    request: a clock asked to run then looks like one that does."""
    return request.param


@pytest.fixture
def run(logic_program, resource):
    """The state after the last step."""
    def steps(*names: str) -> dict[str, str]:
        found = logic_program("LogicHardware").run(f"resource={resource}", *names).steps()
        assert all(step["forbids"] == "0" and step["claimed"] == "no" for step in found), "a claim or Forbid() was left"
        return found[-1]
    return steps


def untouched(step: dict[str, str]) -> bool:
    """The bring-up ended before the block's interrupts, and left its register alone."""
    return step["up"] == "no" and step["served"] == "no" and int(step["ictrl"], 16) == 0


@pytest.mark.parametrize("found", ["0", "1"])
def test_the_clock_is_on_while_the_block_is_up_and_as_found_after(run, found):
    step = run(f"clock={found}", "up")
    assert (step["served"], int(step["served_ictrl"], 16) & ENABLED) == ("yes", ENABLED)
    assert (step["rate"], step["clock"]) == (MAX_RATE, found)
    assert int(step["ictrl"], 16) & ENABLED == 0        # the interrupts off again, as found


@pytest.mark.parametrize("steps", [
    ("clock=0", "answers=0"),       # no answer at all
    ("clock=1", "answers=0"),
    ("clock=0", "answers=1"),       # none after its state
    ("clock=0", "answers=3"),       # none to the request to switch it on
    ("clock=0", "answers=4"),       # none to the question whether it runs now
    ("clock=0", "refuses=5"),       # the same, the later ones answered
    ("clock=0", "floor", "refuses=2"),      # off at its lowest rate, and no higher one known
    ("clock=0", "floor", "refuses=3"),      # nor set
    ("clock=2",),                   # the firmware has no such clock
    ("clock=3",),
    ("clock=0", "stuck"),           # asked, but it stays off
    ("clock=0", "untagged"),        # a firmware that does not know the requests
])
def test_without_a_clock_that_runs_no_register_is_touched(run, steps):
    assert untouched(run(*steps, "up"))


@pytest.mark.parametrize("found", ["0", "1"])
def test_a_clock_called_off_at_its_lowest_rate_runs_at_the_highest(run, found):
    """A Pi 5's firmware, as a start finds it: the clock counts as on only after a higher rate was set."""
    step = run(f"clock={found}", "floor", "dead", "up")
    assert (step["served"], step["rate"], step["clock"]) == ("yes", MAX_RATE, "0")


@pytest.mark.parametrize("iommu", [(), ("iommu=0",)])
def test_no_register_is_read_before_the_clock_runs(run, iommu):
    """Read too early, the version is wrong and the IOMMU translates: the block would stay down."""
    assert run("clock=0", *iommu, "dead", "up")["served"] == "yes"


def test_a_clock_perhaps_switched_on_is_switched_off_again(run):
    """The request to switch it on goes unanswered: it may be on all the same."""
    step = run("clock=0", "answers=3", "up")
    assert (untouched(step), step["requests"]) == (True, "6")


@pytest.mark.parametrize("request_no", ["2", "3"])
def test_a_rate_that_cannot_be_set_does_not_matter(run, request_no):
    """Neither the highest rate not known nor the request to set it unanswered, where the clock runs all the same."""
    step = run("clock=0", f"refuses={request_no}", "up")
    assert (step["served"], step["rate"]) == ("yes", "0")


@pytest.mark.parametrize("ctrl", ["1", "0x80000001", "0xffffffff"])
def test_behind_an_iommu_that_translates_the_block_stays_down(run, ctrl):
    step = run("clock=0", f"iommu={ctrl}", "up")
    assert (untouched(step), step["clock"]) == (True, "0")


def test_an_iommu_that_is_off_is_no_obstacle(run):
    assert run("clock=0", "iommu=0", "up")["served"] == "yes"


def test_a_block_of_another_version_stays_down(run):
    step = run("clock=0", "version=0x203", "up")
    assert (untouched(step), step["clock"]) == (True, "0")


@pytest.mark.parametrize("request_no", ["1", "2", "3", "4", "5"])
def test_a_reset_before_the_clock_runs_leaves_the_register(run, request_no):
    """It comes while the firmware is asked for the clock: the registers are found, but nothing may touch them."""
    step = run("clock=0", "stuck", f"ictrl={FOUND:#x}", f"reset_at={request_no}", "up")
    assert int(step["ictrl"], 16) == FOUND


def test_a_reset_as_the_clock_stops_leaves_the_register(run):
    """It comes during the last request, which switches the clock off: the register keeps what the take-down wrote."""
    steps = ("clock=0", f"ictrl={FOUND:#x}")
    down = run(*steps, "up")
    assert run(*steps, f"reset_at={down['requests']}", "up")["ictrl"] == down["ictrl"]


@pytest.mark.parametrize("steps", [(), ("clock=2", "up"), ("clock=0", "iommu=1", "up"), ("clock=0", "up")])
def test_a_reset_while_the_block_is_down_leaves_the_register(run, steps):
    steps = (f"ictrl={FOUND:#x}", *steps)
    before = run(*steps, "version=0x202")["ictrl"]      # a step that changes nothing, for the state without "up"
    assert run(*steps, "reset")["ictrl"] == before
