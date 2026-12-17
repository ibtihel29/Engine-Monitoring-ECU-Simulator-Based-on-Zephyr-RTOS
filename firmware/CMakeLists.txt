# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ecu_monitor VERSION 2.0.0 LANGUAGES C)

target_include_directories(app PRIVATE include)

target_sources(app PRIVATE
  src/main.c
  src/plant_model.c
  src/sampler.c
  src/ect_sensor.c
  src/diagnostics.c
  src/dtc.c
  src/fault_inject.c
  src/health.c
  src/telemetry.c
  src/shell_cmds.c
)

target_compile_definitions(app PRIVATE ECU_FW_VERSION="${PROJECT_VERSION}")
