# SPDX-License-Identifier: GPL-2.0
"""Main10 through VCTest DECODE (developer-guide.md section 4.4): the 10-bit column frames bit exact in all ten bits
against the host's FFmpeg, at 1080p and at 4K; the rate; what a program gets that asks for the 8-bit columns by name;
the pictures through a converter that reads 10-bit columns."""
import pytest
from videocodectest.tools import assert_nothing_left, backend, status, vctest

NATIVE = "OUTFORMAT NV12_10_COL128"
VCERR_UNSUPPORTED = -6


def decode(device, material, clip, extra="", ref=True, timeout=300):
    """VCTest DECODE of a clip of the fixtures, natively, against its column reference unless @ref is False."""
    args = f"DECODE {material.ram(clip)} {NATIVE}"
    if ref:
        args += f" REF {material.ram(clip.replace('.h265', '.colmd5'))}"
    return vctest(device, f"{args} {extra}", timeout)


@pytest.fixture(scope="module")
def converter10(device) -> None:
    """For a test that sees Main10 pictures through a converter: one that reads the 10-bit columns."""
    if not any(row["kind"] == "converter" and "NV12_10_COL128" in row.get("input_formats", "").split(",")
               for row in vctest(device, "CODECS", 30).group("codec")):
        pytest.skip("nothing on this machine converts 10-bit column frames")


@pytest.mark.smoke
def test_bit_exact_10(device, material):
    """Three hundred pictures of 1080p Main10 as the block wrote them: every sample's ten bits the same as ffmpeg's."""
    r = decode(device, material, "clip1080_10.h265")
    assert r.passed, r.kv.get("fail")
    assert r.num("decode.frames") == 300 and r.num("stream.0.width") == 1920
    assert r.num("frame.first.mem_width") == 1920, "20 columns of 96 samples"
    assert r.num("ref.compared") == 300 and r.num("ref.mismatches") == 0


def test_bit_exact_4k_10(device, material):
    """Main10 at 3840x2160, which the backend refused while it narrowed the pictures itself: bit exact too."""
    r = decode(device, material, "clip4k_10.h265")
    assert r.passed, r.kv.get("fail")
    assert r.num("decode.frames") == 24 and r.num("stream.0.width") == 3840
    assert r.num("ref.compared") == 24 and r.num("ref.mismatches") == 0


@pytest.mark.covers("VCB_GetInfo")
def test_pictures_counted(device, material):
    """The backend counts every picture it queued for the block; the status lists it."""
    before = int(backend(status(device), "rpivid.codec").get("counter.pictures", 0))
    r = decode(device, material, "clip1080_10.h265", "NOHASH FRAMED", ref=False)
    assert r.passed, r.kv.get("fail")
    after = int(backend(status(device), "rpivid.codec").get("counter.pictures", 0))
    assert after - before == 300, f"pictures {before} -> {after}"


def test_speed_10(device, material, baselines):
    """The rate at 1080p Main10, the frames handed out as decoded: the baseline of the hardware and the 68k."""
    r = decode(device, material, "clip1080_10.h265", "NOHASH", ref=False, timeout=300)
    assert r.passed, r.kv.get("fail")
    baselines.check_near("h265.1080_10.columns_fps", r.num("decode.fps"), higher=True, tolerance="10%")


@pytest.mark.covers("VCEV_Error", "VCERR_UNSUPPORTED")
def test_eight_bit_columns_by_name_are_refused(device, material):
    """A program that asks for the 8-bit columns by name gets no 10-bit film: VCERR_UNSUPPORTED (-6) at its first
    picture (the session's error event), no hang, and no frame of another format than asked for."""
    r = vctest(device, f"DECODE {material.ram('clip1080_10.h265')} OUTFORMAT NV12_COL128 NOHASH", 60)
    assert r.rc == 20 and r.num("session.error", r.num("error", 0)) == VCERR_UNSUPPORTED, f"rc {r.rc}: {r.kv.get('fail')}"
    assert r.num("decode.frames", 0) == 0


def test_ten_bit_columns_by_name_refuse_an_eight_bit_film(device, material):
    """The other way round: the 10-bit columns asked for by name, an 8-bit film."""
    r = vctest(device, f"DECODE {material.ram('clip720.h265')} {NATIVE} NOHASH", 60)
    assert r.rc == 20 and r.num("session.error", r.num("error", 0)) == VCERR_UNSUPPORTED, f"rc {r.rc}: {r.kv.get('fail')}"


@pytest.mark.usefixtures("converter10")
@pytest.mark.parametrize("clip, pictures", [("clip1080_10.h265", 300), ("clip4k_10.h265", 24)])
def test_through_a_converter(device, material, clip, pictures):
    """A screen's format: the frontend puts a converter that reads 10-bit columns behind the decoder; every picture
    comes out."""
    r = vctest(device, f"DECODE {material.ram(clip)} OUTFORMAT BGRA32 NOHASH", 300)
    assert r.passed, r.kv.get("fail")
    assert r.num("decode.frames") == pictures


@pytest.mark.smoke
def test_nothing_left(device):
    """No session left on the backend, every picture accounted for."""
    r = status(device)
    b = backend(r, "rpivid.codec")
    assert int(b["sessions"]) == 0, f"{b['sessions']} sessions still open"
    assert_nothing_left(device)
