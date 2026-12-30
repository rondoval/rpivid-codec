# Release notes - rpivid-codec 0.8

- **It takes the machine's addresses from the device tree:** where the HEVC
  block's registers are and which RAM the VideoCore reaches. So it goes on
  working with an Emu68 that lays the machine out in another way.
- A program that hands the decoder frame memory of its own gets a refusal for
  Chip RAM, which was never of use there.
- **An H.265 video no longer risks a frozen Amiga when the Pi's firmware does
  not answer:** the block is left alone unless the firmware says its clock runs,
  and the video fails to open (error `-9`).
- **On an Emu68 that is too old, an H.265 video fails to open instead of
  crashing the Amiga.** Emu68 1.1.0-beta.1 is one of those.
- **10-bit video up to 4096x2304,** where it stopped at 1920x1088. The driver
  no longer narrows 10-bit pictures to 8 bits itself: it hands them out as
  decoded, and the converter behind it deals with them. On a Pi 4 or CM4 that
  is `videocore.codec`, which narrows them as this driver did, at the same
  cost: about 6 ms a 1080p picture, four times that at 4K, so a 10-bit 4K film
  may not reach its full rate. **It needs `videocodec.library` and
  `videocore.codec` 0.9**, from the same Kinora archive: with older ones a
  10-bit video stops with error `-6`. Kinora's Install script installs them
  together.
- 8-bit decoding on a Pi 4 is unchanged.
- **On a Pi 5** the HEVC block is found too, and with `pisp.codec` of
  videocodec-library 0.9 players show H.265 there, on 24- and 32-bit screens.
  It needs an Emu68 whose device tree gives the block's addresses. The
  pictures' memory now starts on 128 bytes, which that converter asks for.
- **For programmers:** the 10-bit codec row writes `VCF_NV12_10_COL128`, up to
  4096x2304, level 5.1. A program that asks for `VCF_NV12_COL128` by name no
  longer gets a 10-bit film narrowed: it is refused (`VCERR_UNSUPPORTED`). Ask
  for `VCF_NV12_10_COL128`, or for no format and read `VCStreamInfo.Format`.
  The `narrowed` counter is gone.
- It takes its interrupt from `interrupt.library` on an Emu68 that has it, and
  from `gic400.library`, as before, on every other.
- **For developers:** it builds with emu68-common 3.0 and needs a toolchain image with `interrupt.library`'s headers.
  `tests/run.sh host` tests on the PC what is read from the device tree, and how
  the block is started and stopped.


# Release notes - rpivid-codec 0.7

- **It says what it decodes at 10 bits:** it now has a codec line for H.265 Main 10, up to
  1920x1088, beside the one for 8 bits, up to 4096x2304, so a player choosing among an HLS
  stream's picture sizes takes one it can decode. `VCInfo CODECS` of `videocodec.library`
  0.8 shows both; with 0.7 decoding works as before.
- Decoding is unchanged.


# Release notes - rpivid-codec 0.6

- **It comes with Kinora.** `rpivid.codec` now ships in
  [Kinora](https://github.com/rondoval/kinora)'s archive, beside the video
  libraries ([videocodec-library](https://github.com/rondoval/videocodec-library)),
  and Kinora's Install script copies it to `LIBS:videocodec/` with them, with
  the player or without it, on every machine. On a Pi 3, which has no HEVC
  block, it offers no codec and an H.265 video fails to open; nothing else
  changes. It needs `videocodec.library` 0.7.
- Decoding is unchanged.
- **For developers:** the repository is `rpivid-codec` now (it was
  `emu68-rpivid-codec`), and builds inside Kinora.

Version 0.5 shipped in the Emu68 driver stack, as `emu68-rpivid-codec`.

# Release notes - emu68-rpivid-codec 0.5

First release: 0.5. H.265 (HEVC) video on the Raspberry Pi 4's own HEVC block,
for AmigaOS on a PiStorm with a Pi 4 or CM4.

**Experimental.** The stack's Install script copies `rpivid.codec` with its
`videocodec` part, which it offers unticked. A Pi 3 has no HEVC block: there an
H.265 video fails to open.

- **H.265 through `videocodec.library`.** `rpivid.codec` is a second codec
  driver beside `videocore.codec`: a program that plays video through the
  library plays H.265 too, in the format and at the size it asks for, the
  VideoCore converting and scaling each picture.
- **8-bit H.265 up to 4096x2304, 4K full screen at 30 fps.** The block decodes
  about 340 1080p pictures a second; the 68k reads only the headers, about
  0.7 ms a 1080p picture.
- **10-bit H.265 up to 1080p**, shown at 8 bits. Showing 10 bits would need
  the graphics card driver (`VideoCore.card` under Picasso96) to put the
  pictures on screen as a 10-bit overlay, which it does not do; so the 68k
  narrows each picture to 8 bits, about 6 ms at 1080p. That is why larger
  10-bit video is refused; so are 4:2:2, 4:4:4 and 12-bit video.
- **True colours.** The pictures are converted to the screen's colours by what
  the stream says it holds (BT.709 or BT.601, limited or full range), and by
  the usual rule where it says nothing: BT.709 from 720 rows up, BT.601 below.
  This needs emu68-vchiq-library 0.6.
- **Damaged and odd streams keep playing:** a lost or broken picture costs the
  pictures up to the next key picture at most, and packets of any size work.
  Checked against the HEVC conformance set.
