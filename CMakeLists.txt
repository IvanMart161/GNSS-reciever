cmake_minimum_required(VERSION 3.10)
project(GNSS_Receiver_Pipeline)

find_package(Verilator REQUIRED)
find_package(Eigen3 REQUIRED)

file(MAKE_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(COARSE_RTL_SRCS
    rtl_coarse/top_acqu.sv
    rtl_coarse/buffer_loop.sv
    rtl_coarse/CIC_loop.sv
    rtl_coarse/mixer_loop.sv
    rtl_coarse/nco_loop.sv
    rtl_coarse/doppler_nco.sv
    rtl_coarse/complex_mixer.sv
    rtl_coarse/FFT/FFT.sv
    rtl_coarse/IFFT/IFFT.sv
    rtl_coarse/power_detector.sv
    rtl_coarse/spectrum_multiplier.sv)

set(TRACKING_RTL_SRCS
    rtl_track/tracker_channel.sv rtl_track/code_nco.sv
    rtl_track/gold_generator.sv rtl_track/mixer.sv rtl_track/nco.sv
    rtl_track/corr_accumulator.sv)

# Единый исполняемый файл вместо двух
add_executable(gps_sim sim/main.cpp sim/tb_coarse.cpp sim/tb_track.cpp)

target_include_directories(gps_sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
                                           ${CMAKE_CURRENT_SOURCE_DIR}/sim)
# На Apple Silicon (ARM64) флаг -mcpu=native предпочтительнее -march=native
target_compile_options(gps_sim PRIVATE -O3 -mcpu=native)
target_link_libraries(gps_sim PRIVATE Eigen3::Eigen)

verilate(
    gps_sim
    SOURCES
    ${COARSE_RTL_SRCS}
    TOP_MODULE
    top_acqu
    INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/rtl_coarse/FFT
    ${CMAKE_CURRENT_SOURCE_DIR}/rtl_coarse/IFFT
    ${CMAKE_CURRENT_SOURCE_DIR}/rtl_coarse
    VERILATOR_ARGS
    "--trace"
    "-Wno-fatal"
    "-Wno-UNUSEDSIGNAL"
    "-Wno-SYNCASYNCNET"
    "-Wno-PINCONNECTEMPTY"
    "-Wno-TIMESCALEMOD"
    "-Wno-WIDTHTRUNC"
    "-Wno-WIDTHEXPAND"
    OPT_FAST
    "-O3"
    PREFIX
    Vtop_acqu)

verilate(
    gps_sim
    SOURCES
    ${TRACKING_RTL_SRCS}
    TOP_MODULE
    tracker_channel
    INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/rtl_track
    VERILATOR_ARGS
    "--trace"
    "-Wno-fatal"
    "-Wno-UNUSEDSIGNAL"
    "-Wno-SYNCASYNCNET"
    "-Wno-PINCONNECTEMPTY"
    "-Wno-TIMESCALEMOD"
    OPT_FAST
    "-O3"
    PREFIX
    Vtracker_channel)

add_executable(signal_gen sim/generator_GPS_signal.cpp)
target_include_directories(signal_gen
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(signal_gen PRIVATE -O3)

add_custom_target(
    gen
    COMMAND $<TARGET_FILE:signal_gen>
    DEPENDS signal_gen
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin
    COMMENT ">>> [GEN] Генерация тестового GPS IF сигнала...")

add_custom_target(
    run
    COMMAND $<TARGET_FILE:gps_sim>
    DEPENDS gps_sim
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT ">>> Запуск единого стенда gps_sim...")
