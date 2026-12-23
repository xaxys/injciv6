cmake_minimum_required(VERSION 3.20)
project(injciv6_linux_gui VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

set(ICV6_INC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../inc")

add_library(injciv6_linux_core STATIC
    src/config_ipc.cpp
    src/i18n.cpp
    src/net_utils.cpp
    src/linux_sys.cpp
)
target_include_directories(injciv6_linux_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ICV6_INC_DIR}"
)
target_link_libraries(injciv6_linux_core PUBLIC Qt6::Core Qt6::Network pthread)
target_compile_options(injciv6_linux_core PRIVATE -Wall -Wextra)

add_executable(injciv6-linux-gui
    src/main.cpp
    src/mainwindow.cpp
    src/topo_widget.cpp
)
target_link_libraries(injciv6-linux-gui PRIVATE injciv6_linux_core Qt6::Widgets)
target_compile_options(injciv6-linux-gui PRIVATE -Wall -Wextra)

set_target_properties(injciv6-linux-gui PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../bin"
)

enable_testing()
add_executable(test_linux_core tests/test_linux_core.cpp)
target_link_libraries(test_linux_core PRIVATE injciv6_linux_core)
target_compile_options(test_linux_core PRIVATE -Wall -Wextra)
add_test(NAME test_linux_core COMMAND test_linux_core)
