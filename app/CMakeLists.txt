cmake_minimum_required(VERSION 3.20)

# for global installs
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

# populates the $PROJECT_NAME var and this is what the output files are named
project(capstone)

# app is a predesignated target that zephyr uses
target_sources(app PRIVATE
    src/main.c
    src/qspi_pattern.c
    src/hfxo.c
    src/ble_adv.c
    src/modulator.c
    src/rf_switch.c
    src/switch_ctrl.c
    src/pmic.c
    src/hr.c
    src/maxm86161.c
)

target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
