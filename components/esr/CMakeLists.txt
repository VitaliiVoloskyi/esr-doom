# The ESR software rasterizer, built from a checkout of the ESR repository.
# Default: next to this project (../ESR). Override with ESR_DIR in the
# environment, e.g. `ESR_DIR=/path/to/ESR pio run`.
if(DEFINED ENV{ESR_DIR})
    set(esr_dir $ENV{ESR_DIR})
else()
    get_filename_component(esr_dir "${CMAKE_CURRENT_LIST_DIR}/../../../ESR" ABSOLUTE)
endif()
if(NOT EXISTS "${esr_dir}/include/esr/esr.h")
    message(FATAL_ERROR "ESR not found at ${esr_dir}: clone it there or set ESR_DIR")
endif()

file(GLOB esr_srcs ${esr_dir}/src/core/*.cpp)

idf_component_register(
    SRCS ${esr_srcs}
    INCLUDE_DIRS ${esr_dir}/include
    REQUIRES esp_timer esp_hw_support heap
)
# The rasterizer is the hot loop of the whole game.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
