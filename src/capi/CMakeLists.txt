# The C interface. A static archive by default, like the engine itself, so a host links one
# self-contained pair of archives; BUILD_SHARED_LIBS makes it a DLL / shared object instead.
add_library(tabulasonora_c c_api.cpp)
add_library(ts::tabulasonora_c ALIAS tabulasonora_c)

set_target_properties(tabulasonora_c PROPERTIES
    EXPORT_NAME tabulasonora_c
    POSITION_INDEPENDENT_CODE ON
    WINDOWS_EXPORT_ALL_SYMBOLS ON)

target_include_directories(tabulasonora_c
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

target_link_libraries(tabulasonora_c
    PUBLIC
        ts::tabulasonora
    PRIVATE
        $<BUILD_INTERFACE:ts::warnings>)

if(TS_INSTALL)
    install(TARGETS tabulasonora_c
        EXPORT TabulaSonoraTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
