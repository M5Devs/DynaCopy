# Included by CPack at packaging time. Keep portable archives free of an
# installation prefix while retaining /usr for Debian packages.
if(CPACK_GENERATOR STREQUAL "TGZ" OR CPACK_GENERATOR STREQUAL "ZIP")
    set(CPACK_PACKAGING_INSTALL_PREFIX "")
endif()
