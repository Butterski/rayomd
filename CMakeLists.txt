# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" RAYOMD_VERSION LIMIT_COUNT 1)
project(rayomd VERSION ${RAYOMD_VERSION} LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(RAYOMD_TOP_LEVEL ON)
else()
    set(RAYOMD_TOP_LEVEL OFF)
endif()
option(RAYOMD_BUILD_CLI "Build the rayomd command-line tool" ${RAYOMD_TOP_LEVEL})

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

option(RAYOMD_USE_CURL "Use libcurl for HTTP/HTTPS image URLs on non-Windows" OFF)
# --serve --json, protocol 1 for front ends (the MCP server, editor plugins): its request reader,
# src/cli/serve_request.cpp, and the session loop, 12 KB of the Linux binary. OFF answers
# `--serve --json` with an error (exit 2); everything else and every PDF stay the same.
option(RAYOMD_SERVE_JSON "Build --serve --json (protocol 1 for front ends)" ON)
# Emoji in the colours of the system's emoji font (--emoji, docs/development/native_emoji.md): the reader of such fonts, the marks
# and the glyphs of PDF and PNG pages, 76 KB of the Linux binary. OFF answers `--emoji` with an error (exit 2); every document
# without the option stays the same.
option(RAYOMD_EMOJI "Build --emoji (emoji in colour in PDF and PNG)" ON)
option(RAYOMD_ENABLE_LTO "Enable interprocedural optimization for measured release experiments" OFF)
option(RAYOMD_ENABLE_PROFILING "Enable phase timing and allocation counters" OFF)
option(RAYOMD_ENABLE_TSAN "Enable ThreadSanitizer on supported non-Windows builds" OFF)
# A fully static Linux CLI, glibc linked in: no runtime dependency and a process that starts
# about 0.3 ms sooner, for about 0.9 MB more executable. The release ships it beside the default
# build. musl instead of glibc was 0.9 MB smaller but its allocator slowed exports.
option(RAYOMD_STATIC "Link the Linux CLI fully statically, glibc included" OFF)
if(RAYOMD_STATIC AND (WIN32 OR APPLE))
    message(FATAL_ERROR "RAYOMD_STATIC is for Linux; Windows release builds are static already.")
endif()
if(RAYOMD_STATIC AND RAYOMD_USE_CURL)
    message(FATAL_ERROR "RAYOMD_STATIC cannot link libcurl and its TLS stack statically.")
endif()
# libFuzzer targets of the engine's untrusted-input entry points (tests/fuzz/), clang only. The
# normal build never builds them; a test build runs their regression inputs without libFuzzer.
option(RAYOMD_FUZZ "Build the libFuzzer targets of tests/fuzz (clang, ASan and UBSan)" OFF)
# The output formats compiled in (docs/development/native_*.md), any of rayomd_known_formats. A
# format left out leaves its sources out, as MinGW's linker keeps functions nothing calls.
set(rayomd_known_formats pdf epub docx pptx odt html png)
set(RAYOMD_FORMATS "${rayomd_known_formats}" CACHE STRING "Output formats compiled in: ${rayomd_known_formats}")
foreach(format IN LISTS rayomd_known_formats)
    string(TOUPPER "${format}" name)
    set(RAYOMD_FORMAT_${name} 0)
endforeach()
set(rayomd_any_format OFF)
foreach(format IN LISTS RAYOMD_FORMATS)
    if(NOT format IN_LIST rayomd_known_formats)
        message(FATAL_ERROR "RAYOMD_FORMATS: '${format}' is no format; use any of \"${rayomd_known_formats}\".")
    endif()
    string(TOUPPER "${format}" name)
    set(RAYOMD_FORMAT_${name} 1)
    set(rayomd_any_format ON)
endforeach()
if(NOT rayomd_any_format)
    message(FATAL_ERROR "RAYOMD_FORMATS: no format; use any of \"${rayomd_known_formats}\".")
endif()
# What is compiled in, for the sources: RAYOMD_FORMAT_X and RAYOMD_EMOJI, 0 or 1.
function(rayomd_part_definitions target scope)
    foreach(format IN LISTS rayomd_known_formats)
        string(TOUPPER "${format}" name)
        target_compile_definitions(${target} ${scope} RAYOMD_FORMAT_${name}=${RAYOMD_FORMAT_${name}})
    endforeach()
    target_compile_definitions(${target} ${scope} RAYOMD_EMOJI=$<BOOL:${RAYOMD_EMOJI}>)
endfunction()

# No multiply-add fused into one operation with one rounding, as GCC makes them by itself where the CPU it builds for has
# them (-march=native, Ubuntu's amd64v3 GCC, ARM): a document gives the same bytes from every build (17 of 243 exports of the
# documentation did not), and the vector code those of the C++ it is held to. Plain x86-64 has no such operation: its code is
# the same with and without the flag.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-ffp-contract=off)
endif()

function(rayomd_release_flags target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        if(WIN32)
            # No -fdata-sections: MinGW's GCC then puts zero-initialized statics into .data$name
            # sections, written out as zeros in the file (the 256 KB font cache and the inflater's
            # 43 KB fixed tables: 310 KB of the executable), instead of .bss.
            target_compile_options(${target} PRIVATE
                $<$<CONFIG:Release>:-O2>
                $<$<CONFIG:Release>:-fno-exceptions>
                $<$<CONFIG:Release>:-fno-rtti>
                $<$<CONFIG:Release>:-ffunction-sections>)
            target_link_options(${target} PRIVATE
                $<$<CONFIG:Release>:-s>
                $<$<CONFIG:Release>:-static-libgcc>
                $<$<CONFIG:Release>:-static-libstdc++>
                $<$<CONFIG:Release>:-static>
                $<$<CONFIG:Release>:-Wl,--gc-sections>)
        elseif(APPLE)
            target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:-O3>)
            target_link_options(${target} PRIVATE $<$<CONFIG:Release>:-s>)
        else()
            # The C++ runtime is linked in, its unused sections dropped: a process starts 0.6 ms
            # sooner without loading and relocating libstdc++.so, and calls into it skip the PLT
            # (warm builds 5 % faster) for about 180 KB. The code uses no iostreams, which would
            # pull in some 460 KB of locale and stream code here. No exceptions and no RTTI, as on
            # Windows (the code catches nothing: an exception the runtime throws ends the process
            # either way), and no unwind tables, which only that propagation read: 221 KB less.
            target_compile_options(${target} PRIVATE
                $<$<CONFIG:Release>:-O3>
                $<$<CONFIG:Release>:-fno-exceptions>
                $<$<CONFIG:Release>:-fno-rtti>
                $<$<CONFIG:Release>:-fno-asynchronous-unwind-tables>
                $<$<CONFIG:Release>:-fno-unwind-tables>
                $<$<CONFIG:Release>:-ffunction-sections>
                $<$<CONFIG:Release>:-fdata-sections>)
            if(RAYOMD_STATIC)
                # Position-independent, so the kernel maps it at a random address as it does the
                # dynamic build: -static alone overrides the compiler's default PIE and makes an
                # ET_EXEC at a fixed address, a gift to any memory-safety bug in reading untrusted
                # Markdown, SVG, PNG and fonts. glibc relocates it itself at start. Without
                # -static-libgcc and -static-libstdc++, which GCC 13 follows with -Bdynamic even
                # under -static-pie: libc was then linked dynamically, and the program crashed.
                target_compile_options(${target} PRIVATE -fPIE)
                target_link_options(${target} PRIVATE
                    $<$<CONFIG:Release>:-s>
                    $<$<CONFIG:Release>:-Wl,--gc-sections>
                    -static-pie)
            else()
                target_link_options(${target} PRIVATE
                    $<$<CONFIG:Release>:-s>
                    $<$<CONFIG:Release>:-static-libgcc>
                    $<$<CONFIG:Release>:-static-libstdc++>
                    $<$<CONFIG:Release>:-Wl,--gc-sections>)
            endif()
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT APPLE)
            # No padding before jump targets: GCC aligns a target that only jumps reach to 16 bytes
            # (up to 10 bytes of no-ops, which nothing executes, as the code before it jumps away),
            # some 15 KB of the code. The same instructions run (callgrind: the eight warm
            # fixtures within +0.02 %), cycles within the A/A noise. Loops keep their alignment.
            target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:-falign-jumps=1>)
        endif()
    endif()
endfunction()

# Warnings for RayoMD's own C++ (GCC and Clang): -Wall -Wextra -Wshadow, as cpp-best-practices
# recommends. Not errors: a newer compiler's new warnings must not break a build.
function(rayomd_warnings target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wshadow>")
    endif()
endfunction()

function(rayomd_common_definitions target)
    target_compile_definitions(${target} PRIVATE RAYOMD_VERSION="${PROJECT_VERSION}")
endfunction()

# A dynamic glibc build does not link libm: rounding, sqrt and fmod are RayoMD's own
# (src/common/exact_math.h) and svg.cpp loads libm.so.6 for its transcendental functions when an
# SVG first needs one. A fresh export then starts 0.07 ms sooner (10 page faults fewer); one with
# such an SVG takes 0.04 ms longer. --as-needed drops the -lm the C++ driver adds. Static builds
# link libm.a as before.
set(RAYOMD_LIBM_DLOPEN OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT RAYOMD_STATIC)
    include(CheckSymbolExists)
    check_symbol_exists(gnu_get_libc_version "gnu/libc-version.h" RAYOMD_HAVE_GLIBC)
    if(RAYOMD_HAVE_GLIBC)
        set(RAYOMD_LIBM_DLOPEN ON)
        check_symbol_exists(dlopen "dlfcn.h" RAYOMD_DLOPEN_IN_LIBC)
    endif()
endif()

function(rayomd_libm target)
    if(RAYOMD_LIBM_DLOPEN)
        target_compile_definitions(${target} PRIVATE RAYOMD_LIBM_DLOPEN=1)
        target_link_options(${target} PRIVATE -Wl,--as-needed)
        if(NOT RAYOMD_DLOPEN_IN_LIBC)
            target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endif()
endfunction()

# Release builds with GNU ld on Linux and the like place the code fresh exports run first, in
# the order of src/hot.ld (generated by scripts/hot_sections.py; an INSERT script, so the default
# layout stays for the rest): fewer 64 KB windows of code to fault in. Names it lists that no
# longer exist match nothing. The headers, the code and the constants are one mapping (-z
# noseparate-code, the linker's own default before binutils 2.31): two mappings less to make at each
# start, a window at each of their seams, 4 KB of padding. The constants can then be executed as code;
# they are read-only as before, and the program stays position-independent with its RELRO.
set(RAYOMD_HOT_SECTIONS OFF)
if(NOT WIN32 AND NOT APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    separate_arguments(rayomd_linker_flags UNIX_COMMAND "${CMAKE_EXE_LINKER_FLAGS}")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} ${rayomd_linker_flags} -Wl,--version
        OUTPUT_VARIABLE rayomd_linker_version ERROR_QUIET)
    if(rayomd_linker_version MATCHES "^GNU ld")
        set(RAYOMD_HOT_SECTIONS ON)
    endif()
endif()

function(rayomd_hot_sections target)
    if(RAYOMD_HOT_SECTIONS)
        set(script "${CMAKE_CURRENT_SOURCE_DIR}/src/hot.ld")
        target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:-Wl,-T,${script}>"
            "$<$<CONFIG:Release>:-Wl,-z,noseparate-code>")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${script}")
    endif()
endfunction()

function(rayomd_experiments target)
    if(RAYOMD_ENABLE_LTO)
        include(CheckIPOSupported)
        check_ipo_supported(RESULT rayomd_ipo_supported OUTPUT rayomd_ipo_error)
        if(NOT rayomd_ipo_supported)
            message(FATAL_ERROR "RAYOMD_ENABLE_LTO is unsupported: ${rayomd_ipo_error}")
        endif()
        set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()

    if(RAYOMD_ENABLE_PROFILING)
        target_sources(${target} PRIVATE src/common/profiling.cpp)
        target_compile_definitions(${target} PRIVATE RAYOMD_ENABLE_PROFILING=1)
    endif()

    if(RAYOMD_ENABLE_TSAN)
        if(WIN32 OR NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            message(FATAL_ERROR "RAYOMD_ENABLE_TSAN requires GCC or Clang on a non-Windows build")
        endif()
        target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=thread)
    endif()
endfunction()

# Recovery is cold, opt-in code, the math parser and layout run only for documents with
# formulas, options and themes are parsed once per run, a theme's header, footer and cover, the
# page numbers, PDF/A's metadata and the footnotes' numbering are made once per document, page footnotes keep
# their account once per note, an OpenType font's CFF table is read once and subset once per
# document, an HTML block is mapped once, the notes a document embeds or links to are read once,
# the image encoder's threads only hand out segments that flate.cpp compresses, and the command
# lines parse their arguments, list a batch and write its report once per run (--bench and
# --serve only call the engine in their loops), and a BuildSession compares and replays its tape
# a run of blocks at a time (copies, not per-byte work). The Bidirectional Algorithm runs once a paragraph of text
# that has right-to-left letters. Optimize these translation units for package size
# while leaving the performance-critical renderer and parser on the normal release flags.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(
        src/cli/main_cli.cpp
        src/cli/serve_request.cpp
        src/win32/main_windows_cli.cpp
        src/cli/std_throws.cpp
        src/cli/no_unwind.cpp
        src/common/batch_report.cpp
        src/core/rayomd_pdf_source.cpp
        src/core/image_cache.cpp
        src/common/large_room.cpp
        src/core/image_encoder.cpp
        src/core/math_parser.cpp
        src/core/math_layout.cpp
        src/core/export_options.cpp
        src/core/theme.cpp
        src/core/pdfa.cpp
        src/core/file_identifier.cpp
        src/core/footnotes.cpp
        src/core/contents.cpp
        src/core/label.cpp
        src/core/crossref.cpp
        src/core/book.cpp
        src/core/svg.cpp
        src/core/pdf_page.cpp
        src/core/pdf_page_row.cpp
        src/core/kept_pdfs.cpp
        src/core/pdf_read/document.cpp
        src/core/pdf_read/filters.cpp
        src/core/pdf_read/syntax.cpp
        src/core/mermaid.cpp
        src/core/cff.cpp
        src/core/tagged.cpp
        src/core/formula_texts.cpp
        src/core/text_string.cpp
        src/core/spoken_math.cpp
        src/core/html_blocks.cpp
        src/core/access_policy.cpp
        src/core/dialect.cpp
        src/core/diagram_cache.cpp
        src/core/long_page.cpp
        src/core/page_notes.cpp
        src/core/vault.cpp
        src/core/embeds.cpp
        src/core/front_matter.cpp
        src/core/anchors.cpp
        src/core/image_source.cpp
        src/core/helper_pool.cpp
        src/common/path.cpp
        src/common/thread_object.cpp
        src/common/file_pieces.cpp
        src/core/build_session.cpp
        src/core/page_numbers.cpp
        src/core/zip_writer.cpp
        src/core/xml_text.cpp
        src/core/export_shared.cpp
        src/core/style_colors.cpp
        src/core/export_parse.cpp
        src/core/picture_store.cpp
        src/core/photo_fit.cpp
        src/core/opc.cpp
        src/core/font_names.cpp
        src/core/math_text.cpp
        src/core/math_plain.cpp
        src/core/deck.cpp
        src/core/deck_looks.cpp
        src/core/slides.cpp
        src/core/slide_flow.cpp
        src/core/slide_right.cpp
        src/core/font_families.cpp
        src/core/unicode_props.cpp
        src/core/bidi.cpp
        src/core/right_text.cpp
        src/core/shaping.cpp
        src/core/color_font.cpp
        src/core/emoji.cpp
        src/core/emoji_fonts.cpp
        src/core/color_tile.cpp
        src/core/epub.cpp
        src/core/epub_xhtml.cpp
        src/core/html_export.cpp
        src/core/image_info.cpp
        src/core/docx.cpp
        src/core/docx_body.cpp
        src/core/docx_source.cpp
        src/core/pptx.cpp
        src/core/pptx_shapes.cpp
        src/core/face_files.cpp
        src/core/odt.cpp
        src/core/odt_body.cpp
        src/raster/path.cpp
        src/raster/stroke.cpp
        src/raster/sfnt.cpp
        src/raster/glyf.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-Os>")
    # A formula is parsed and laid out a node at a time, and a document such as tester.md has
    # thousands: at -Os GCC copies and zeroes the layout's 64-byte boxes with `rep movs`/`rep stos`,
    # which take tens of cycles to start, and calls every one-line helper. Vector loops for those
    # and inlining up to 12 instructions: tester.md x700 -10.8 % cycles for 9 KB, where -O2 gave
    # -15.7 % for 52 KB. The CFF subsetter interprets every charstring a CJK document shows the
    # same way: a fresh export of a page of CJK -12.7 % for 2.2 KB (performance.md, round 5).
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag(-mstringop-strategy=vector_loop RAYOMD_HAVE_STRINGOP_STRATEGY)
        set(small_step_options -Os --param=max-inline-insns-size=12)
        if(RAYOMD_HAVE_STRINGOP_STRATEGY)
            list(APPEND small_step_options -mstringop-strategy=vector_loop)
        endif()
        set_source_files_properties(src/core/math_parser.cpp src/core/math_layout.cpp src/core/cff.cpp src/core/omml.cpp
            src/core/mathml.cpp
            PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:${small_step_options}>")
    endif()
    # The DEFLATE encoder of --compress and re-encoded images: -O2 is within 1 % of -O3 on
    # RayoMD's streams at half the code; the inflater, 1.5 % slower than -O3 at 8.9 KB of code
    # against 17.7. The highlighter's lexers read every byte of a code block: 1.5 times as fast at
    # -O2 as at -Os. The HTML scanner reads every byte of the tags in a document, and Obsidian's
    # rewrite every byte of a note on every build of a preview. Tables are split 16 bytes a step.
    # --black-text's scan reads every page.
    # The PNG filters are vector code of their own: -O3 only vectorized their scalar ends (36 KB).
    # The XML check reads every byte of each diagram and SVG image an EPUB stores: README.md's EPUB
    # 6.2 % faster (8.6 % fewer instructions) for 3.8 KB; at -Os its comparisons with literals
    # called strlen. The raster kernels blend and accumulate every pixel a DOCX picture draws: at
    # -Os their vector helpers were calls. A DOCX picture's form interpreter and PNG writer, the
    # rasterizer's sweep and the canvas's span sinks run per operator, cell and row: diagrams.md
    # 11 % faster for 17 KB (the stroker, flattener and glyph readers at -O2: 1 % for 11 KB more).
    # An HTML page has its images as base64: every byte of them. PNG pages paint their operators, blend
    # their letters' masks and decode their JPEGs a pixel at a time. A page of a PDF file is scanned 64 bytes a step.
    set_source_files_properties(src/core/flate.cpp src/core/flate_block.cpp src/core/part_deflate.cpp src/core/inflate.cpp src/core/highlight.cpp
        src/core/html.cpp src/core/table_rows.cpp
        src/core/dialect_rewrite.cpp src/core/print_colors.cpp src/core/png_filter.cpp src/common/crc32.cpp
        src/core/xml_check.cpp src/raster/kernels.cpp src/core/form_raster.cpp src/core/png_codec.cpp src/raster/raster.cpp
        src/raster/canvas.cpp src/raster/display_list.cpp src/raster/palette.cpp src/common/base64.cpp src/core/content_painter.cpp src/core/page_text.cpp
        src/core/page_raster.cpp src/core/tile_kernels.cpp src/core/page_png.cpp src/core/indexed_png.cpp src/raster/glyph_masks.cpp src/raster/jpeg.cpp src/raster/jpeg_bits.cpp src/raster/jpeg_kernels.cpp
        src/raster/jpeg_encode.cpp src/raster/plane_scale.cpp src/core/table_columns.cpp src/core/table_words.cpp src/core/text_way.cpp src/core/pdf_operators.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-O2>")
    # The command lines' terminate handler rethrows the exception it reports.
    set_source_files_properties(src/cli/terminate.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions;$<$<CONFIG:Release>:-Os>")
endif()

# libdeflate's decompressor (third_party/libdeflate, v1.26, the files it needs and unchanged) is
# the tests' independent reference for RayoMD's own inflater (src/core/inflate.cpp) and encoder
# (src/core/flate.cpp); no product links it.
add_library(rayomd_inflate STATIC EXCLUDE_FROM_ALL
    third_party/libdeflate/lib/deflate_decompress.c
    third_party/libdeflate/lib/utils.c
    third_party/libdeflate/lib/x86/cpu_features.c)
target_include_directories(rayomd_inflate PUBLIC third_party/libdeflate)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rayomd_inflate PRIVATE
        $<$<CONFIG:Release>:-O2>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>)
endif()

# The exporter's sources, shared by both command lines and the core tests. The order is the
# Linux link order: changing it moves code in the binary.
set(RAYOMD_CORE_SOURCES
    src/core/tiny_pdf.cpp
    src/core/theme.cpp
    src/core/pdfa.cpp
    src/core/file_identifier.cpp
    src/core/png_filter.cpp
    src/core/flate.cpp
    src/core/flate_block.cpp
    src/core/image_cache.cpp
    src/common/large_room.cpp
    src/core/image_encoder.cpp
    src/core/inflate.cpp
    src/core/export_options.cpp
    src/core/inline_markdown.cpp
    src/core/markdown_parser.cpp
    src/core/table_rows.cpp
    src/core/footnotes.cpp
    src/core/highlight.cpp
    src/core/html.cpp
    src/core/html_blocks.cpp
    src/core/contents.cpp
    src/core/label.cpp
    src/core/crossref.cpp
    src/core/book.cpp
    src/core/svg.cpp
    src/core/cff.cpp
    src/core/tagged.cpp
    src/core/formula_texts.cpp
    src/core/text_string.cpp
    src/core/spoken_math.cpp
    src/core/mathml.cpp
    src/core/xml_text.cpp
    src/core/math_parser.cpp
    src/core/math_layout.cpp
    src/common/text_utils.cpp
    src/common/batch_report.cpp
    src/common/file_io.cpp
    src/common/exact_math.cpp
    src/core/rayomd_pdf_source.cpp
    src/core/access_policy.cpp
    src/core/dialect.cpp
    src/core/text_way.cpp
    src/core/mermaid.cpp
    src/core/diagram_cache.cpp
    src/core/dialect_rewrite.cpp
    src/core/long_page.cpp
    src/core/page_notes.cpp
    src/core/vault.cpp
    src/core/embeds.cpp
    src/core/print_colors.cpp
    src/core/word_bounds.cpp
    src/common/path.cpp
    src/common/thread_object.cpp
    src/core/page_numbers.cpp
    src/core/front_matter.cpp
    src/core/anchors.cpp
    src/core/image_source.cpp
    src/core/helper_pool.cpp
    src/core/style_colors.cpp
    src/core/image_info.cpp
    src/core/deck.cpp
    src/core/deck_looks.cpp
    src/core/slides.cpp
    src/core/slide_flow.cpp
    src/core/slide_right.cpp
    src/core/font_families.cpp
    src/common/file_pieces.cpp
    src/core/math_text.cpp
    src/core/math_plain.cpp
    src/core/table_columns.cpp
    src/core/unicode_props.cpp
    src/core/bidi.cpp
    src/core/right_text.cpp
    src/core/shaping.cpp
    src/core/pdf_page.cpp
    src/core/pdf_page_row.cpp
    src/core/kept_pdfs.cpp
    src/core/pdf_operators.cpp
    src/core/pdf_read/document.cpp
    src/core/pdf_read/filters.cpp
    src/core/pdf_read/syntax.cpp
    src/core/color_font.cpp
    src/core/emoji.cpp
    src/core/emoji_fonts.cpp)
# The page layout and what only it needs: the core is compiled whole for the formats made of pages
# (PDF, PPTX, PNG) and without these for the others. A unit EPUB calls stays shared.
set(RAYOMD_PDF_ONLY_SOURCES
    src/core/tiny_pdf.cpp
    src/core/theme.cpp
    src/core/pdfa.cpp
    src/core/png_filter.cpp
    src/core/image_cache.cpp
    src/common/large_room.cpp
    src/core/image_encoder.cpp
    src/core/inflate.cpp
    src/core/svg.cpp
    src/core/tagged.cpp
    src/core/formula_texts.cpp
    src/core/text_string.cpp
    src/core/spoken_math.cpp
    src/core/mathml.cpp
    src/core/xml_text.cpp
    src/core/diagram_cache.cpp
    src/core/long_page.cpp
    src/core/page_notes.cpp
    src/core/print_colors.cpp
    src/core/word_bounds.cpp
    src/core/page_numbers.cpp
    src/core/deck.cpp
    src/core/deck_looks.cpp
    src/core/slides.cpp
    src/core/slide_flow.cpp
    src/core/slide_right.cpp
    src/core/font_families.cpp
    src/core/math_text.cpp
    src/core/math_plain.cpp
    src/core/table_columns.cpp
    src/core/unicode_props.cpp
    src/core/bidi.cpp
    src/core/right_text.cpp
    src/core/shaping.cpp
    src/core/pdf_page.cpp
    src/core/pdf_page_row.cpp
    src/core/kept_pdfs.cpp
    src/core/pdf_operators.cpp
    src/core/pdf_read/document.cpp
    src/core/pdf_read/filters.cpp
    src/core/pdf_read/syntax.cpp
    src/core/color_font.cpp
    src/core/emoji.cpp
    src/core/emoji_fonts.cpp)
# What the outputs without a layout of their own share (the parse, XML and ZIP), then what some of
# them do, then each format's own, after the shared sources: the PDF build's link order stays as it
# was. A unit in several lists is compiled once (REMOVE_DUPLICATES, below).
set(RAYOMD_PACKAGE_SOURCES
    src/common/crc32.cpp
    src/core/zip_writer.cpp
    src/core/part_deflate.cpp
    src/core/packed_parts.cpp
    src/core/xml_check.cpp
    src/core/xml_text.cpp
    src/core/export_shared.cpp
    src/core/export_parse.cpp
    src/core/math_text.cpp
    src/core/math_plain.cpp
    src/core/table_columns.cpp)
# Photos of any output that takes images: turned and reduced (photo_fit.h).
set(RAYOMD_PHOTO_SOURCES
    src/core/photo_fit.cpp
    src/core/image_cache.cpp
    src/core/image_info.cpp
    src/common/large_room.cpp
    src/raster/jpeg.cpp
    src/raster/jpeg_bits.cpp
    src/raster/jpeg_kernels.cpp
    src/raster/jpeg_encode.cpp
    src/raster/plane_scale.cpp)
# Drawing: SVG pictures beside their SVG (DOCX, PPTX, ODT) and pages (PNG).
set(RAYOMD_RASTER_SOURCES
    src/core/content_painter.cpp
    src/core/face_files.cpp
    src/core/font_families.cpp
    src/core/png_codec.cpp
    src/core/indexed_png.cpp
    src/common/crc32.cpp
    src/raster/path.cpp
    src/raster/raster.cpp
    src/raster/stroke.cpp
    src/raster/canvas.cpp
    src/raster/display_list.cpp
    src/raster/palette.cpp
    src/raster/kernels.cpp
    src/raster/sfnt.cpp
    src/raster/glyf.cpp
    src/raster/glyph_masks.cpp)
# What drawing takes of the page layout's units (the SVG converter, PNG filters, the threaded PNG
# row encoder, the inflater and the image cache), where the core is not compiled whole.
set(RAYOMD_RASTER_CORE_SOURCES
    src/core/svg.cpp
    src/core/png_filter.cpp
    src/common/large_room.cpp
    src/core/image_encoder.cpp
    src/core/inflate.cpp
    src/core/image_cache.cpp)
set(RAYOMD_XHTML_SOURCES src/core/epub_xhtml.cpp src/core/table_words.cpp)   # EPUB, HTML
set(RAYOMD_OPC_SOURCES src/core/opc.cpp src/core/omml.cpp)   # DOCX, PPTX
set(RAYOMD_OFFICE_SOURCES   # DOCX, PPTX, ODT
    src/core/form_raster.cpp
    src/core/font_names.cpp
    src/core/picture_store.cpp)
set(RAYOMD_EPUB_SOURCES src/core/epub.cpp)
set(RAYOMD_DOCX_SOURCES
    src/core/docx.cpp
    src/core/docx_body.cpp
    src/core/table_columns.cpp)
set(RAYOMD_PPTX_SOURCES
    src/core/pptx.cpp
    src/core/pptx_shapes.cpp)
set(RAYOMD_HTML_SOURCES src/core/html_export.cpp src/common/base64.cpp)
set(RAYOMD_PNG_SOURCES
    src/core/page_raster.cpp
    src/core/color_tile.cpp
    src/core/tile_kernels.cpp
    src/core/page_png.cpp
    src/core/page_text.cpp
    src/raster/jpeg.cpp
    src/raster/jpeg_bits.cpp
    src/raster/jpeg_kernels.cpp)
set(RAYOMD_ODT_SOURCES
    src/core/odt.cpp
    src/core/odt_body.cpp
    src/core/mathml.cpp
    src/core/table_columns.cpp)
# What pages take of those to read a font of emoji (color_font.cpp) and its pictures.
set(RAYOMD_EMOJI_SOURCES
    src/core/face_files.cpp
    src/core/png_codec.cpp
    src/common/crc32.cpp
    src/raster/path.cpp
    src/raster/sfnt.cpp
    src/raster/glyf.cpp)
# The engine of this build's formats.
set(RAYOMD_ENGINE_SOURCES ${RAYOMD_CORE_SOURCES})
if(NOT (RAYOMD_FORMAT_PDF OR RAYOMD_FORMAT_PPTX OR RAYOMD_FORMAT_PNG))
    list(REMOVE_ITEM RAYOMD_ENGINE_SOURCES ${RAYOMD_PDF_ONLY_SOURCES})
elseif(RAYOMD_EMOJI)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_EMOJI_SOURCES})
endif()
if(RAYOMD_FORMAT_EPUB OR RAYOMD_FORMAT_DOCX OR RAYOMD_FORMAT_PPTX OR RAYOMD_FORMAT_ODT OR RAYOMD_FORMAT_HTML)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_PACKAGE_SOURCES})
endif()
if(RAYOMD_FORMAT_EPUB)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_EPUB_SOURCES})
endif()
if(RAYOMD_FORMAT_EPUB OR RAYOMD_FORMAT_HTML)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_XHTML_SOURCES})
endif()
if(RAYOMD_FORMAT_DOCX)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_DOCX_SOURCES})
endif()
if(RAYOMD_FORMAT_PPTX)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_PPTX_SOURCES})
endif()
if(RAYOMD_FORMAT_DOCX OR RAYOMD_FORMAT_PPTX)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_OPC_SOURCES})
endif()
if(RAYOMD_FORMAT_DOCX OR RAYOMD_FORMAT_PPTX OR RAYOMD_FORMAT_ODT)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_OFFICE_SOURCES})
endif()
if(RAYOMD_FORMAT_HTML)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_HTML_SOURCES})
endif()
if(RAYOMD_FORMAT_PNG)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_PNG_SOURCES})
endif()
if(RAYOMD_FORMAT_ODT)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_ODT_SOURCES})
endif()
if(RAYOMD_FORMAT_DOCX OR RAYOMD_FORMAT_PPTX OR RAYOMD_FORMAT_ODT OR RAYOMD_FORMAT_PNG)
    list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_RASTER_SOURCES} ${RAYOMD_RASTER_CORE_SOURCES})
endif()
list(APPEND RAYOMD_ENGINE_SOURCES ${RAYOMD_PHOTO_SOURCES})
if(NOT RAYOMD_EMOJI)
    list(REMOVE_ITEM RAYOMD_ENGINE_SOURCES
        src/core/color_font.cpp src/core/emoji.cpp src/core/emoji_fonts.cpp src/core/color_tile.cpp
        src/core/tile_kernels.cpp)
endif()
list(REMOVE_DUPLICATES RAYOMD_ENGINE_SOURCES)
# BuildSession (incremental builds for an editor's preview): only the engine library and the core
# tests have it, compiled with RAYOMD_BUILD_SESSION; the command lines make no session and carry
# none of its code (MinGW's linker kept 24 KB of it in rayomd.exe when it was there unused).
# session_parse.cpp compiles markdown_parser.cpp a second time with the session's parse hooks.
# A build without PDF output has no session.
if(RAYOMD_FORMAT_PDF)
    set(RAYOMD_SESSION_SOURCES src/core/build_session.cpp src/core/session_parse.cpp)
else()
    set(RAYOMD_SESSION_SOURCES)
endif()
# A DOCX's parts with where their text comes from in the Markdown (docx_source.h, for an editor whose
# user edits the page): only the engine library and the core tests have it, compiled with
# RAYOMD_VIEWER. inline_trace.cpp compiles inline_markdown.cpp a second time with its notes.
if(RAYOMD_FORMAT_DOCX)
    set(RAYOMD_VIEWER_SOURCES src/core/docx_source.cpp src/core/inline_trace.cpp)
else()
    set(RAYOMD_VIEWER_SOURCES)
endif()

if(NOT WIN32)
    if(RAYOMD_USE_CURL)
        find_package(CURL REQUIRED)
    endif()
endif()

# The exporter as a static library for other programs (rayomd-gui adds this directory with
# add_subdirectory). Not built by default; rayomd's own executables compile the sources directly.
# It has DrawColorTile without PNG output too, for a program that shows emoji in text of its own.
set(RAYOMD_LIBRARY_SOURCES ${RAYOMD_ENGINE_SOURCES} ${RAYOMD_SESSION_SOURCES} ${RAYOMD_VIEWER_SOURCES})
if(RAYOMD_EMOJI AND "src/core/color_font.cpp" IN_LIST RAYOMD_LIBRARY_SOURCES)
    list(APPEND RAYOMD_LIBRARY_SOURCES src/core/color_tile.cpp src/core/tile_kernels.cpp ${RAYOMD_RASTER_SOURCES})
    list(REMOVE_DUPLICATES RAYOMD_LIBRARY_SOURCES)
endif()
add_library(rayomd_engine STATIC EXCLUDE_FROM_ALL ${RAYOMD_LIBRARY_SOURCES})
add_library(rayomd::engine ALIAS rayomd_engine)
target_include_directories(rayomd_engine PUBLIC include src)
if(RAYOMD_FORMAT_PDF)
    target_compile_definitions(rayomd_engine PRIVATE RAYOMD_BUILD_SESSION)
endif()
if(RAYOMD_FORMAT_DOCX)
    target_compile_definitions(rayomd_engine PRIVATE RAYOMD_VIEWER)
endif()
rayomd_part_definitions(rayomd_engine PUBLIC)
target_link_libraries(rayomd_engine PUBLIC Threads::Threads)
if(WIN32)
    target_compile_definitions(rayomd_engine PUBLIC UNICODE _UNICODE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_sources(rayomd_engine PRIVATE src/win32/delay_image_load.cpp src/win32/delay_image_import_pointers.cpp)
        target_link_libraries(rayomd_engine PUBLIC windowscodecs)
    else()
        target_link_libraries(rayomd_engine PUBLIC ole32 winhttp windowscodecs ws2_32)
    endif()
elseif(RAYOMD_USE_CURL)
    target_link_libraries(rayomd_engine PUBLIC CURL::libcurl)
    target_compile_definitions(rayomd_engine PRIVATE RAYOMD_USE_CURL=1)
endif()
if(RAYOMD_LIBM_DLOPEN)
    target_compile_definitions(rayomd_engine PRIVATE RAYOMD_LIBM_DLOPEN=1)
    if(NOT RAYOMD_DLOPEN_IN_LIBC)
        target_link_libraries(rayomd_engine INTERFACE ${CMAKE_DL_LIBS})
    endif()
endif()
rayomd_common_definitions(rayomd_engine)
rayomd_release_flags(rayomd_engine)
rayomd_warnings(rayomd_engine)

if(RAYOMD_BUILD_CLI)
    if(WIN32)
        enable_language(RC)
        add_executable(rayomd ${RAYOMD_ENGINE_SOURCES} src/win32/main_windows_cli.cpp src/win32/rayomd.rc)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_sources(rayomd PRIVATE
                src/win32/delay_load.cpp
                src/win32/delay_import_pointers.cpp
                src/win32/delay_image_load.cpp
                src/win32/delay_image_import_pointers.cpp)
            target_link_options(rayomd PRIVATE -Wl,--wrap=CommandLineToArgvW)
            if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                # Release builds, compiled without exceptions: libstdc++'s throws abort where they
                # are made, without its exception runtime (std_throws.cpp, no_unwind.cpp; as on
                # Linux). libstdc++'s string members one by one, not its whole string-inst.o.
                target_sources(rayomd PRIVATE
                    $<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/std_throws.cpp>
                    $<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/no_unwind.cpp>
                    $<$<NOT:$<CONFIG:Release>>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/terminate.cpp>
                    src/win32/string_instances.cpp)
            else()
                target_sources(rayomd PRIVATE src/cli/terminate.cpp)
            endif()
        endif()
        target_compile_definitions(rayomd PRIVATE UNICODE _UNICODE)
        target_include_directories(rayomd PRIVATE include)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_link_libraries(rayomd PRIVATE windowscodecs Threads::Threads)
        else()
            target_link_libraries(rayomd PRIVATE
                shell32 ole32 winhttp windowscodecs ws2_32 Threads::Threads)
        endif()
        rayomd_common_definitions(rayomd)
        rayomd_release_flags(rayomd)
        rayomd_warnings(rayomd)
        rayomd_experiments(rayomd)
    else()
        add_executable(rayomd ${RAYOMD_ENGINE_SOURCES} src/cli/main_cli.cpp)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT APPLE)
            # Release builds, compiled without exceptions: libstdc++'s throws abort where they are
            # made (std_throws.cpp).
            target_sources(rayomd PRIVATE $<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/std_throws.cpp>)
            # Release builds: a throw aborts without unwinding, and the unwind tables nothing
            # reads are dropped; no_unwind.cpp's terminate handler takes terminate.cpp's place.
            # In the static build no_unwind.cpp also stands for what glibc's libc.a calls of
            # libgcc's unwinder (a thread's exit and cancellation, stdio's cleanups), so it does
            # not link libgcc_eh.a and its tables either (107 KB).
            target_sources(rayomd PRIVATE
                $<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/no_unwind.cpp>
                $<$<NOT:$<CONFIG:Release>>:${CMAKE_CURRENT_SOURCE_DIR}/src/cli/terminate.cpp>)
            if(RAYOMD_HOT_SECTIONS)
                set(script "${CMAKE_CURRENT_SOURCE_DIR}/src/cli/no_unwind.ld")
                target_link_options(rayomd PRIVATE "$<$<CONFIG:Release>:-Wl,-T,${script}>")
                set_property(TARGET rayomd APPEND PROPERTY LINK_DEPENDS "${script}")
            endif()
        endif()
        target_include_directories(rayomd PRIVATE include)
        target_link_libraries(rayomd PRIVATE Threads::Threads)
        if(RAYOMD_USE_CURL)
            target_link_libraries(rayomd PRIVATE CURL::libcurl)
            target_compile_definitions(rayomd PRIVATE RAYOMD_USE_CURL=1)
        endif()
        rayomd_common_definitions(rayomd)
        rayomd_libm(rayomd)
        rayomd_release_flags(rayomd)
        rayomd_warnings(rayomd)
        rayomd_hot_sections(rayomd)
        rayomd_experiments(rayomd)
    endif()
    if(RAYOMD_SERVE_JSON)
        target_sources(rayomd PRIVATE src/cli/serve_request.cpp)
        target_compile_definitions(rayomd PRIVATE RAYOMD_SERVE_JSON=1)
    endif()
    rayomd_part_definitions(rayomd PRIVATE)
endif()

# The tests and the fuzz targets cover every format and emoji in colour: a build without one of them has neither.
if(RAYOMD_TOP_LEVEL AND RAYOMD_EMOJI AND RAYOMD_FORMAT_PDF AND RAYOMD_FORMAT_EPUB AND RAYOMD_FORMAT_DOCX AND RAYOMD_FORMAT_PPTX
   AND RAYOMD_FORMAT_ODT AND RAYOMD_FORMAT_HTML AND RAYOMD_FORMAT_PNG)
    include(CTest)
    if(BUILD_TESTING)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        # With libstdc++'s checks of indexes and iterators, which some distributions build everything with (Arch).
        add_executable(rayomd-core-tests tests/core_tests.cpp ${RAYOMD_ENGINE_SOURCES} ${RAYOMD_SESSION_SOURCES}
            ${RAYOMD_VIEWER_SOURCES})
        target_include_directories(rayomd-core-tests PRIVATE include)
        target_compile_definitions(rayomd-core-tests PRIVATE RAYOMD_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            RAYOMD_BUILD_SESSION RAYOMD_VIEWER _GLIBCXX_ASSERTIONS)
        rayomd_libm(rayomd-core-tests)
        target_link_libraries(rayomd-core-tests PRIVATE rayomd_inflate Threads::Threads)
        if(WIN32)
            target_link_libraries(rayomd-core-tests PRIVATE ole32 winhttp windowscodecs ws2_32)
        endif()
        rayomd_release_flags(rayomd-core-tests)
        rayomd_warnings(rayomd-core-tests)
        rayomd_experiments(rayomd-core-tests)
        rayomd_part_definitions(rayomd-core-tests PRIVATE)
        add_test(NAME rayomd-core COMMAND rayomd-core-tests)
        if(Python3_Interpreter_FOUND AND TARGET rayomd)
            add_test(
                NAME rayomd-cli
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_cli.py"
                    --binary "$<TARGET_FILE:rayomd>")
        endif()
    endif()
    if(RAYOMD_FUZZ OR (BUILD_TESTING AND NOT WIN32))
        add_subdirectory(tests/fuzz)
    endif()
endif()