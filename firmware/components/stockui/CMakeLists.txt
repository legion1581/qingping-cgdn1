idf_component_register(SRCS "stockui.c" INCLUDE_DIRS "." REQUIRES gfx levels PRIV_REQUIRES esp_common)

# The digit fonts, icons and logo are stored deflated (tools/pack_assets.py) and
# unpacked into PSRAM at start-up by stockui_assets_unpack().
set(gen "${CMAKE_CURRENT_BINARY_DIR}/packed")
set(tool "${COMPONENT_DIR}/../../../tools/pack_assets.py")
set(art digit_fonts.c stock_assets.c weather_icons.c boot_logo.c)
list(TRANSFORM art PREPEND "${COMPONENT_DIR}/" OUTPUT_VARIABLE art_in)
list(TRANSFORM art PREPEND "${gen}/" OUTPUT_VARIABLE art_out)
add_custom_command(OUTPUT ${art_out} ${gen}/stockui_assets.c
  COMMAND ${PYTHON} ${tool} stockui_assets ${gen} ${art_in}
  DEPENDS ${art_in} ${tool}
  VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE ${art_out} ${gen}/stockui_assets.c)
