# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Add this line to disable the specific warning
add_compile_options(-Wno-missing-field-initializers)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)

# 社区修改版版本号：从 2.4.101 起编号，与官方 2.4.x 区分（见仓库根目录 MODIFICATIONS.md）
set(PROJECT_VER "2.4.108")
project(YiHeZai)
