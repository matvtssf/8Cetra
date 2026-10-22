# The icon replacement workbench's two helpers. This is a STANDALONE project — it is not part of the
# main build — so the product tree is untouched. Configure it once against the same Qt kit the app uses:
#
#   cmake -S tools/icon_workbench -B tools/icon_workbench/build -G Ninja \
#         -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64
#   cmake --build tools/icon_workbench/build
#
# icon_dump   renders every glyph 8Cetra draws in code to PNGs in reference/ (1x exact + 8x zoom)
# svg_render  rasterizes an SVG file to a transparent PNG at a given size — the same QSvgRenderer
#             rendering the migrated app would perform, so previews are authoritative
cmake_minimum_required(VERSION 3.21)
project(akseq_icon_workbench LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Svg)

add_executable(icon_dump dump_icons.cpp "${CMAKE_CURRENT_LIST_DIR}/../../ui/icons.cpp")
target_include_directories(icon_dump PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../ui")
target_link_libraries(icon_dump PRIVATE Qt6::Core Qt6::Gui)

add_executable(svg_render svg_render.cpp)
target_link_libraries(svg_render PRIVATE Qt6::Core Qt6::Gui Qt6::Svg)
