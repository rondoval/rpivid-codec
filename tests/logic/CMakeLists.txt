# The logic tier's programs (developer-guide.md section 4.3): the backend's own sources built as CLI
# programs for vamos on the host, never installed (emu68-common's emu68_logic_program()). Each includes the
# sources under test, so their static functions are in reach.
emu68_logic_program(LogicTree
    SOURCES tree.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/cmdgen
    LIBRARIES VideoCodec::headers
    OPTIONS -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow -Wmissing-prototypes -Wstrict-prototypes)
# The codec table prints the name; nothing else reads them.
target_compile_definitions(LogicTree PRIVATE LIBRARY_NAME="rpivid.codec")
# emu68_logic_program() selects exec's cache calls, with which emu68_has_dcache_range_ops() is always TRUE.
# This program tests that check, and its sources have no cache operation (vamos does not run Emu68's opcodes).
target_compile_options(LogicTree PRIVATE -UEMU68_FORCE_LVO_CACHE_OPS)
# The bring-up over a model of the firmware and the registers.
emu68_logic_program(LogicHardware
    SOURCES hardware.c ${PROJECT_SOURCE_DIR}/src/cmdgen/hevc_d_h265.c # hevc_d_round_up_size()
    INCLUDES ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/cmdgen
    LIBRARIES VideoCodec::headers
    OPTIONS -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow -Wmissing-prototypes -Wstrict-prototypes)
