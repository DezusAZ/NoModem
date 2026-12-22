set(repo ${CMAKE_CURRENT_LIST_DIR}/../../..)
set(scan ${repo}/apps/cell_scan/main)

# The front end (app_main.c: radio worker + console; ui.c: menus; lcd.c: the panel and drawing; board.c: power,
# buttons, battery, LED) on top of cell_scan's scan and cell search, unchanged.
idf_component_register(SRCS "app_main.c" "ui.c" "lcd.c" "board.c" "log.c"
                            "${scan}/scan.c" "${scan}/pss.c" "${scan}/sss.c" "${scan}/synth.c" "${scan}/sib1.c"
                            "${repo}/apps/lab_shell.c"
                       INCLUDE_DIRS "." "${scan}" "${repo}/apps"
                       REQUIRES esp_sdr sdr_os lte_phy board_xtal esp_timer nvs_flash esp_lcd esp_driver_spi
                                esp_driver_gpio esp_driver_ledc esp_driver_rmt esp_driver_pcnt esp_driver_i2c esp_psram spiffs)
target_include_directories(${COMPONENT_LIB} PRIVATE ${repo}/components/lte_phy)
set_source_files_properties(${scan}/pss.c ${scan}/sss.c ${scan}/synth.c PROPERTIES COMPILE_OPTIONS "-O2;-ffast-math")

set(stamp_h ${CMAKE_BINARY_DIR}/build_stamp/build_stamp.h)
add_custom_target(lte_build_stamp
  COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${repo} -DOUT=${stamp_h}
          -P ${repo}/apps/build_stamp.cmake
  BYPRODUCTS ${stamp_h}
  COMMENT "Refreshing the build stamp")
add_dependencies(${COMPONENT_LIB} lte_build_stamp)
set_source_files_properties(app_main.c PROPERTIES COMPILE_OPTIONS "-include;${stamp_h}"
                                                  OBJECT_DEPENDS ${stamp_h})
