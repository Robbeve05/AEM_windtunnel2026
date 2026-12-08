idf_component_register(SRCS main.c bench_core.c SafetyIO.c DigitalOutputs.c I2CBus.c INCLUDE_DIRS "../include" REQUIRES driver esp_timer esp_system esp-modbus mbdiag)
