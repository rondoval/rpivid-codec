# The logic tier's program (developer-guide.md section 4.4): the backend's own sources built as a CLI
# program for vamos on the host, never installed (emu68-common's emu68_logic_program()). It includes the
# sources under test, so their static functions are in reach.
emu68_logic_program(LogicTree
    SOURCES tree.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/cmdgen
    LIBRARIES VideoCodec::headers
    OPTIONS -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow -Wmissing-prototypes -Wstrict-prototypes)
# The codec table prints the name; nothing else reads them.
target_compile_definitions(LogicTree PRIVATE LIBRARY_NAME="rpivid.codec")
