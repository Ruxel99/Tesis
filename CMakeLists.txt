cmake_minimum_required(VERSION 3.16)

# Toolchain y target deben estar seteados antes de incluir el toolchain de IDF.
# Setear con: idf.py set-target esp32s3

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(firehub VERSION 1.0.0 LANGUAGES C)
