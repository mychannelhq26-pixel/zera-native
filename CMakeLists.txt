cmake_minimum_required(VERSION 3.22.1)
project(zera_jvm C)

add_library(zera_jvm SHARED
    zera_jvm.c
)

find_library(log-lib log)

target_link_libraries(zera_jvm
    ${log-lib}
    dl
)
