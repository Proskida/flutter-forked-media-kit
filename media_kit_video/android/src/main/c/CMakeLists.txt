cmake_minimum_required(VERSION 3.10)

project(media_kit_video C)

add_library(media_kit_video SHARED mpv_detach.c)

target_compile_options(media_kit_video PRIVATE -Wall -Wextra -Werror)

target_link_libraries(media_kit_video ${CMAKE_DL_LIBS})
