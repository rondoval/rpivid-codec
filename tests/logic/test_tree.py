# SPDX-License-Identifier: GPL-2.0
"""What the backend takes from the device tree (hw_locate.c and the codec table, under vamos): the HEVC block, the
clock, and the RAM that the block and the VideoCore's ISP both reach, on the boards' trees in today's form and in the
new one. The rules are those of the device tree contract (emu68-driver-stack/docs/devicetree-contract-proposal.md, 5.2)."""
from __future__ import annotations

from pathlib import Path

import pytest
from emu68test.vamos import grouped

pytestmark = pytest.mark.logic

PROGRAM = "LogicTree"
OWN = Path(__file__).resolve().parents[1] / "trees"
BOARDS = ("cm4", "cm4-guest", "pi3", "pi3-guest", "pi5", "pi5-guest")
CM4 = ("cm4", "cm4-guest")
OTHERS = ("pi3", "pi3-guest", "pi5", "pi5-guest")

# Emu68's RAM as Exec lists it on a Pi 4 (Kinora's TODO.md, 9), each block less its MemHeader
MIDDLE = (0x08000020, 0x31800000)
LOW = (0x01000020, 0x08000000)
HIGH = (0x41000020, 0x79800000)
ACROSS = (0x30000020, 0x50000000)       # made up: a block that crosses the end of the lowest GiB
FRAME = 0x2F7600                        # a 1080p frame


@pytest.fixture(scope="session")
def blobs(tree_blobs) -> Path:
    """The boards' trees and the suite's own."""
    return tree_blobs(*BOARDS, *(path.stem for path in OWN.glob("*.dts")), own=OWN)


@pytest.fixture
def ask(logic_program, blobs):
    """What each step finds on a tree, with these blocks of RAM."""
    def run(tree: str, *steps: str, ram: tuple[tuple[int, int], ...] = (MIDDLE, LOW, HIGH)) -> list[dict[str, str]]:
        given = [f"ram={start:#x},{end:#x}" for start, end in ram]
        found = logic_program(PROGRAM).run(f"tree=TREES:{tree}.dtb", *given, *steps, volumes={"TREES": blobs}).steps()
        assert all(step["forbids"] == "0" for step in found), "Forbid/Permit left unbalanced"
        return found[1 + len(given):]
    return run


def numbers(step: dict[str, str], *names: str) -> tuple[int, ...]:
    return tuple(int(step[name], 16) for name in names)


def blocks(step: dict[str, str]) -> list[tuple[int, int]]:
    """The RAM left for the pool."""
    return [(int(block["start"], 16), int(block["end"], 16)) for block in grouped(step, "ram")]


@pytest.mark.parametrize("tree, registers, intc", [("cm4", 0xF8B00000, 0xF8B10000), ("cm4-guest", 0xF2B00000, 0xF2B10000)])
def test_the_cm4_s_block_is_found_on_either_form_of_the_tree(ask, tree, registers, intc):
    rows, block = ask(tree, "rows", "locate")
    assert rows["rows"] == "2"      # 8 bits and 10 bits
    assert (block["found"], block["irq"]) == ("yes", "130")
    assert numbers(block, "registers", "intc", "clock") == (registers, intc, 0xF2003004)


@pytest.mark.parametrize("tree", [*OTHERS, "block-reserved"])
def test_without_a_block_of_its_own_the_backend_offers_nothing(ask, tree):
    """A Pi 3 has none; a Pi 5's is another block, and that machine has no ISP to convert its pictures; one Emu68 keeps."""
    rows, block, reach = ask(tree, "rows", "locate", "reach")
    assert (rows["rows"], block["found"], reach["found"]) == ("0", "no", "no")


@pytest.mark.parametrize("tree", ["no-interrupt", "no-clock"])
def test_a_block_that_cannot_be_driven_does_not_start(ask, tree):
    """And its interrupt register stays unknown: the reset guard reads the clock whenever it is set."""
    (block,) = ask(tree, "locate")
    assert block["found"] == "no"
    assert numbers(block, "intc") == (0,)


@pytest.mark.parametrize("tree", CM4)
def test_the_reach_is_the_videocore_s_gib(ask, tree):
    """The block reaches all of the RAM, the ISP that reads its pictures the lowest GiB. A block of RAM across the
    end cannot be cut, so it is left out whole."""
    (reach,) = ask(tree, "reach")
    assert numbers(reach, "start", "end") == (0x01000000, 0x40000000)
    assert blocks(reach) == [MIDDLE, LOW]
    (reach,) = ask(tree, "reach", ram=(ACROSS, LOW))
    assert blocks(reach) == [LOW]


@pytest.mark.parametrize("tree", CM4)
def test_without_ram_in_reach_the_hardware_does_not_start(ask, tree):
    assert ask(tree, "reach", ram=(HIGH, ACROSS))[0]["found"] == "no"


def test_without_a_videocore_the_hardware_does_not_start(ask):
    assert ask("vpu-reserved", "reach")[0]["found"] == "no"


@pytest.mark.parametrize("tree", CM4)
def test_a_client_s_frame_has_to_lie_within_reach(ask, tree):
    """In Fast RAM or RTG memory, to the last byte of the GiB; not in Chip RAM, nor past the end or around it."""
    places = {0x08000000: "yes", 0x32100000: "yes", 0x40000000 - FRAME: "yes",
              0x00100000: "no", 0x00FFFFC0: "no", 0x40000000 - FRAME + 64: "no", 0x41000000: "no", 0xFFFFFFC0: "no"}
    _, *steps = ask(tree, "reach", *(f"covers={start:#x},{FRAME:#x}" for start in places))
    assert [step["covers"] for step in steps] == list(places.values())


def test_the_reach_is_what_both_have(ask):
    """A made-up tree: the end is the VideoCore's, the start the block's."""
    (reach,) = ask("narrow", "reach", ram=(LOW, (0x08000020, 0x20000000), (0x20000020, 0x31800000)))
    assert numbers(reach, "start", "end") == (0x08000000, 0x30000000)
    assert blocks(reach) == [(0x08000020, 0x20000000)]


@pytest.mark.parametrize("tree, address", [("cm4", 0x08000000), ("cm4-guest", 0x08000000), ("moved", 0x48000000)])
def test_the_block_gets_the_addresses_of_its_own_bus(ask, tree, address):
    """The VideoCore's are 0xc0000000 higher, and not the block's business."""
    _, bus = ask(tree, "reach", "bus=0x08000000")
    assert numbers(bus, "bus") == (address,)
