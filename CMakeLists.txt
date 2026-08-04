cmake_minimum_required(VERSION 3.16)

project(raw_view VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Sql)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Sql)

add_executable(raw_view
    src/main.cpp
    src/drop_line_edit.cpp
    src/drop_line_edit.h
    src/tsv_store.cpp
    src/tsv_store.h
    src/analysis_worker.cpp
    src/analysis_worker.h
    src/flame_view.cpp
    src/flame_view.h
    src/main_window.cpp
    src/main_window.h
)

target_link_libraries(raw_view PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Sql
)

add_custom_command(TARGET raw_view POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:raw_view>/gdb"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/gdb/raw_dump.py"
            "$<TARGET_FILE_DIR:raw_view>/gdb/raw_dump.py"
)
