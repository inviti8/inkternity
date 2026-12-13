# Per-generator CPack settings. CPack includes this once for each
# generator it runs, with CPACK_GENERATOR set.
if(CPACK_GENERATOR STREQUAL "WIX")
    # WiX only accepts a .txt or .rtf licence; LICENSE has no extension.
    set(CPACK_RESOURCE_FILE_LICENSE "${CPACK_INKTERNITY_LICENSE_TXT}")
    # Start-menu shortcut. Set here only: for NSIS this variable would add
    # a second shortcut beside the one CPACK_NSIS_MENU_LINKS creates.
    set(CPACK_PACKAGE_EXECUTABLES "inkternity" "Inkternity")
endif()
