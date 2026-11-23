# Project-wide warning and sanitizer flags, applied ONLY to Baccan targets (SPEC ST-2).
add_library(baccan_warnings INTERFACE)
add_library(baccan::warnings ALIAS baccan_warnings)

target_compile_options(baccan_warnings INTERFACE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-Wall -Wextra>
    $<$<AND:$<BOOL:${BACCAN_WERROR}>,$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>>:-Werror>)

if(BACCAN_SANITIZER)
    list(JOIN BACCAN_SANITIZER "," _baccan_san)
    # vptr checks need RTTI, which the RT audio code is built without (-fno-rtti): they would
    # reference typeinfo that does not exist.
    target_compile_options(baccan_warnings INTERFACE -fsanitize=${_baccan_san} -fno-sanitize=vptr
                                                    -fno-omit-frame-pointer)
    target_link_options(baccan_warnings INTERFACE -fsanitize=${_baccan_san})
endif()
