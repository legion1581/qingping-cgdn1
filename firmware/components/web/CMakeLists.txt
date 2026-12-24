idf_component_register(SRCS "web.c" INCLUDE_DIRS "."
                       EMBED_FILES "www/saver_previews.bin"
                       REQUIRES esp_http_server app_update json mbedtls esp_timer esp_app_format esp_psram
                                board sensors settings levels net hk power saver logbuf mq hist weather btproxy memwatch update)

# The page is stored gzipped (88 KB -> ~30 KB of the app slot) and served with
# Content-Encoding: gzip; browsers unpack it. Made at build time from www/index.html
# (tools/build_web.py), so it can never be stale; mtime=0 keeps the build reproducible.
set(page_gz "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(OUTPUT ${page_gz}
  COMMAND ${PYTHON} -c "import gzip,sys; open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(),9,mtime=0))"
          ${COMPONENT_DIR}/www/index.html ${page_gz}
  DEPENDS ${COMPONENT_DIR}/www/index.html
  VERBATIM)
add_custom_target(web_page_gz DEPENDS ${page_gz})
add_dependencies(${COMPONENT_LIB} web_page_gz)
target_add_binary_data(${COMPONENT_LIB} ${page_gz} BINARY)
