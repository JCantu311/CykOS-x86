# CykOS platform for WPE: windows on the cykws window server through
# libcykwin (and libcykgfx). ports/wpewebkit/build.sh copies this directory
# to Source/WebKit/WPEPlatform/wpe/cykos and passes CYKWIN_INCLUDE_DIRS and
# CYKWIN_LIBRARIES.

set(WPEPlatformCykOS_SOURCES
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEDisplayCykOS.cpp
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEKeymapCykOS.cpp
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEToplevelCykOS.cpp
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEViewCykOS.cpp
)

set(WPEPlatformCykOS_INSTALLED_HEADERS
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/wpe-cykos.h
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEDisplayCykOS.h
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEToplevelCykOS.h
    ${WEBKIT_DIR}/WPEPlatform/wpe/cykos/WPEViewCykOS.h
)

set(WPEPlatformCykOS_PRIVATE_INCLUDE_DIRECTORIES
    "${WPEPlatform_PRIVATE_INCLUDE_DIRECTORIES}"
    "${WEBKIT_DIR}/WPEPlatform/wpe/cykos"
    ${CYKWIN_INCLUDE_DIRS}
)

add_library(WPEPlatformCykOS OBJECT ${WPEPlatformCykOS_SOURCES})
target_compile_options(WPEPlatformCykOS PRIVATE ${DEVELOPER_MODE_CXX_FLAGS})
target_include_directories(WPEPlatformCykOS PRIVATE ${WPEPlatformCykOS_PRIVATE_INCLUDE_DIRECTORIES})
target_include_directories(WPEPlatformCykOS SYSTEM PRIVATE ${WPEPlatform_SYSTEM_INCLUDE_DIRECTORIES})
target_link_libraries(WPEPlatformCykOS ${WPEPlatform_LIBRARIES} ${CYKWIN_LIBRARIES})
add_dependencies(WPEPlatformCykOS WPEPlatformGeneratedEnumTypesHeader)

install(FILES ${WPEPlatformCykOS_INSTALLED_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/wpe-webkit-${WPE_API_VERSION}/wpe-platform/wpe/cykos"
        COMPONENT "Development"
)
