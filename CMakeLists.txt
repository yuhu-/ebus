# CMakeLists.txt

cmake_minimum_required(VERSION 3.16.0)
project(ebus VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Ensure all libraries and executables are built with PIC for modern linkers
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Default to Debug build if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

# Check if building for POSIX
if(UNIX)
    add_definitions(-DPOSIX)
    set(POSIX ON)
endif()

# --- Feature Options ---
option(EBUS_SIMULATION "Enable virtual bus simulation mode" OFF)

# --- Library Options ---
option(EBUS_MINIMAL_DIAGNOSTICS "Enable minimal diagnostics" OFF)

# --- Memory Tuning Options ---
# These defaults match protocol_limits.hpp but can be overridden at build time.
# Component Layer
set(EBUS_HANDLER_HISTORY_SIZE 10 CACHE STRING "Number of Handler FSM transition history tracking")
set(EBUS_REQUEST_HISTORY_SIZE 10 CACHE STRING "Number of Request FSM transition history tracking")
# Orchestration Layer
set(EBUS_REACTOR_STACK_SIZE 4096 CACHE STRING "Stack size for Reactor thread")
set(EBUS_REACTOR_PRIORITY 5 CACHE STRING "Priority for Reactor thread")
set(EBUS_BUS_STACK_SIZE 2048 CACHE STRING "Stack size for Bus")
set(EBUS_BUS_PRIORITY 15 CACHE STRING "Priority for Bus thread")
set(EBUS_BUS_SYN_STACK_SIZE 2048 CACHE STRING "Stack size for Bus SYN thread")
set(EBUS_BUS_SYN_PRIORITY 3 CACHE STRING "Priority for Bus SYN thread")
set(EBUS_CLIENT_MANAGER_STACK_SIZE 4096 CACHE STRING "Stack size for Client Manager thread")
set(EBUS_CLIENT_MANAGER_PRIORITY 12 CACHE STRING "Priority for Client Manager thread")
set(EBUS_TELEGRAM_CLIENT_STACK_SIZE 4096 CACHE STRING "Stack size for Telegram Clients thread")
set(EBUS_TELEGRAM_CLIENT_PRIORITY 9 CACHE STRING "Priority for Telegram Clients thread")
# Diagnostics Layer
set(EBUS_UTILIZATION_HISTORY_SIZE 64 CACHE STRING "Number of utilization entries to keep in memory")
set(EBUS_ERROR_HISTORY_SIZE 60 CACHE STRING "Number of error entries to keep in memory")
set(EBUS_TRACE_HISTORY_SIZE 100 CACHE STRING "Number of trace events to keep in memory")
# ClientManager Layer
set(EBUS_CLIENT_BUS_QUEUE_SIZE 16 CACHE STRING "Size of the client bus event queue")
set(EBUS_MAX_CLIENTS 4 CACHE STRING "Maximum number of network bridge clients")
set(EBUS_TELEGRAM_MAX_CLIENTS 4 CACHE STRING "Maximum number of telegram tcp clients")
# Application Layer
set(EBUS_SIGNAL_QUEUE_SIZE 16 CACHE STRING "Size of the reactor signal queue")
set(EBUS_PROTOCOL_QUEUE_SIZE 8 CACHE STRING "Size of the protocol event queue")
set(EBUS_BUS_QUEUE_SIZE 16 CACHE STRING "Size of the bus event queue")
set(EBUS_MAX_DEVICES 16 CACHE STRING "Maximum number of devices to manage")
set(EBUS_SCHEDULER_MAX_ITEMS 8 CACHE STRING "Size of the scheduler queue")
set(EBUS_POLL_MAX_ITEMS 64 CACHE STRING "Size of the poll queue")

set(EBUS_SIMULATION_VAL 0)
if(EBUS_SIMULATION)
    set(EBUS_SIMULATION_VAL 1)
endif()

if(EBUS_MINIMAL_DIAGNOSTICS)
    set(EBUS_HANDLER_HISTORY_SIZE 1 CACHE STRING "Number of Handler FSM transition history tracking")
    set(EBUS_REQUEST_HISTORY_SIZE 1 CACHE STRING "Number of Request FSM transition history tracking")
    set(EBUS_UTILIZATION_HISTORY_SIZE 1 CACHE STRING "Number of utilization entries to keep in memory")
    set(EBUS_ERROR_HISTORY_SIZE 1 CACHE STRING "Number of error entries to keep in memory")
    set(EBUS_TRACE_HISTORY_SIZE 1 CACHE STRING "Number of trace events to keep in memory")
endif()

# Apply definitions globally for the library, tests, and tools
add_compile_definitions(
    EBUS_SIMULATION=${EBUS_SIMULATION_VAL}
    # Component Layer
    EBUS_HANDLER_HISTORY_SIZE=${EBUS_HANDLER_HISTORY_SIZE}
    EBUS_REQUEST_HISTORY_SIZE=${EBUS_REQUEST_HISTORY_SIZE}
    # Orchestration Layer
    EBUS_REACTOR_STACK_SIZE=${EBUS_REACTOR_STACK_SIZE}
    EBUS_REACTOR_PRIORITY=${EBUS_REACTOR_PRIORITY}
    EBUS_BUS_STACK_SIZE=${EBUS_BUS_STACK_SIZE}
    EBUS_BUS_PRIORITY=${EBUS_BUS_PRIORITY}
    EBUS_BUS_SYN_STACK_SIZE=${EBUS_BUS_SYN_STACK_SIZE}
    EBUS_BUS_SYN_PRIORITY=${EBUS_BUS_SYN_PRIORITY}
    EBUS_CLIENT_MANAGER_STACK_SIZE=${EBUS_CLIENT_MANAGER_STACK_SIZE}
    EBUS_CLIENT_MANAGER_PRIORITY=${EBUS_CLIENT_MANAGER_PRIORITY}
    EBUS_TELEGRAM_CLIENT_STACK_SIZE=${EBUS_TELEGRAM_CLIENT_STACK_SIZE}
    EBUS_TELEGRAM_CLIENT_PRIORITY=${EBUS_TELEGRAM_CLIENT_PRIORITY}
    # Diagnostics Layer
    EBUS_UTILIZATION_HISTORY_SIZE=${EBUS_UTILIZATION_HISTORY_SIZE}
    EBUS_ERROR_HISTORY_SIZE=${EBUS_ERROR_HISTORY_SIZE}
    EBUS_TRACE_HISTORY_SIZE=${EBUS_TRACE_HISTORY_SIZE}
    # Networking Layer
    EBUS_CLIENT_BUS_QUEUE_SIZE=${EBUS_CLIENT_BUS_QUEUE_SIZE}
    EBUS_MAX_CLIENTS=${EBUS_MAX_CLIENTS}
    EBUS_TELEGRAM_MAX_CLIENTS=${EBUS_TELEGRAM_MAX_CLIENTS}
    # Application Layer
    EBUS_SIGNAL_QUEUE_SIZE=${EBUS_SIGNAL_QUEUE_SIZE}
    EBUS_PROTOCOL_QUEUE_SIZE=${EBUS_PROTOCOL_QUEUE_SIZE}
    EBUS_BUS_QUEUE_SIZE=${EBUS_BUS_QUEUE_SIZE}
    EBUS_MAX_DEVICES=${EBUS_MAX_DEVICES}
    EBUS_SCHEDULER_MAX_ITEMS=${EBUS_SCHEDULER_MAX_ITEMS}
    EBUS_POLL_MAX_ITEMS=${EBUS_POLL_MAX_ITEMS}
)

if(EBUS_MINIMAL_DIAGNOSTICS)
    add_compile_definitions(EBUS_MINIMAL_DIAGNOSTICS)
endif()

add_subdirectory(src/ebus)

# Host utilities (ebusread, ebusproxy). Standalone builds want
# them; embedding consumers (e.g. firmware test builds) set
# EBUS_BUILD_TOOLS=OFF.
option(EBUS_BUILD_TOOLS "Build host utilities" ON)
if(EBUS_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

# Host tests need the virtual bus and Catch2; the smoke CI job sets this
# to OFF to configure without fetching Catch2.
option(EBUS_BUILD_TESTS "Build host tests" ON)

if(EBUS_SIMULATION AND EBUS_BUILD_TESTS)
    # Prefer a system Catch2 (fast, offline); fall back to FetchContent
    # (CI runners have none installed). Either way the Catch2::Catch2WithMain
    # target exists before tests/ is added.
    find_package(Catch2 3 QUIET)
    if(NOT Catch2_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            Catch2
            GIT_REPOSITORY https://github.com/catchorg/Catch2.git
            GIT_TAG        v3.4.0
        )
        FetchContent_MakeAvailable(Catch2)
    endif()

    enable_testing()

    add_subdirectory(tests)
endif()

if(EBUS_SIMULATION)
    add_subdirectory(examples)
endif()
