cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(vibekeyboard)

# Flash fonts.bin to the "fonts" partition alongside the app
esptool_py_flash_to_partition(flash "fonts" "${CMAKE_SOURCE_DIR}/fonts/fonts.bin")
