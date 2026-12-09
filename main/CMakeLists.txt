idf_component_register(
    SRCS main.c lcd.c joystick.c ${CMAKE_CURRENT_LIST_DIR}/../port/esr_port.c
    INCLUDE_DIRS . ../port
    REQUIRES doomgeneric driver esp_adc esp_timer esp_partition fatfs vfs
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
