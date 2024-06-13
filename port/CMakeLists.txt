# ioLibrary_Driver
add_library(IOLIBRARY_FILES STATIC)

target_include_directories(IOLIBRARY_FILES PRIVATE ${CMAKE_SOURCE_DIR}/rtos)

target_sources(IOLIBRARY_FILES PUBLIC
        ${PORT_DIR}/ioLibrary_Driver/src/w5x00_spi.c
        ${PORT_DIR}/ioLibrary_Driver/src/w5x00_gpio_irq.c
        )

target_include_directories(IOLIBRARY_FILES PUBLIC
        ${WIZNET_DIR}/Ethernet
        ${PORT_DIR}/ioLibrary_Driver/inc
        ${PORT_DIR}
        )

target_link_libraries(IOLIBRARY_FILES LINK_PUBLIC
        pico_stdlib
        hardware_spi
        hardware_dma
        hardware_clocks
        FreeRTOS-Kernel
        )


