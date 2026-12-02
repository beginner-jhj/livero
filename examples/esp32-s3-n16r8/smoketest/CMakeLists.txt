cmake_minimum_required(VERSION 3.16)

# The shared livero component lives next to this project, so every example uses the same one.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(livero_smoketest)
