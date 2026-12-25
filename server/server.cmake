# fourthdown-server: the target, for both CMakeLists.txt.
add_executable(fourthdown-server
    ${CMAKE_CURRENT_LIST_DIR}/fourthdown_server.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../src/live_proto.c)
target_include_directories(fourthdown-server PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src)
target_compile_features(fourthdown-server PRIVATE cxx_std_17 c_std_99)
if(WIN32)
    target_link_libraries(fourthdown-server PRIVATE ws2_32 iphlpapi)
    if(MSVC)
        # one file that runs anywhere, without the Visual C++ runtime
        set_property(TARGET fourthdown-server PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_definitions(fourthdown-server PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
else()
    set_property(TARGET fourthdown-server PROPERTY CXX_EXTENSIONS ON)
    target_link_options(fourthdown-server PRIVATE -static-libstdc++ -static-libgcc)
endif()
