idf_component_register(SRCS "gfx.c" "vfont.c" "inflate.c" INCLUDE_DIRS "." PRIV_REQUIRES esp_common)

# The fonts' bitmaps are stored deflated (tools/pack_assets.py) and unpacked into
# PSRAM at start-up by gfx_assets_unpack(); fonts.c itself stays as generated.
set(gen "${CMAKE_CURRENT_BINARY_DIR}/packed")
set(tool "${COMPONENT_DIR}/../../../tools/pack_assets.py")
add_custom_command(OUTPUT ${gen}/fonts.c ${gen}/gfx_assets.c
  COMMAND ${PYTHON} ${tool} gfx_assets ${gen} ${COMPONENT_DIR}/fonts.c
  DEPENDS ${COMPONENT_DIR}/fonts.c ${tool}
  VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE ${gen}/fonts.c ${gen}/gfx_assets.c)
