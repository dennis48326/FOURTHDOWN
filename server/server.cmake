# fourthdown-server: the target, for both CMakeLists.txt.
# The games it knows (games.hpp): the text of games/*/game.txt, in the program.
file(GLOB FD_GAMES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/games/*/game.txt)
set(FD_BUILT_IN "// Made by server.cmake from server/games.\n#include \"games.hpp\"\nconst BuiltInGame kBuiltInGames[] = {\n")
foreach(one IN LISTS FD_GAMES)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${one})
    get_filename_component(folder ${one} DIRECTORY)
    get_filename_component(folder ${folder} NAME)
    file(READ ${one} text)
    # what the server of the game's maker told it, for games that had one of their own (blaze.hpp)
    set(ea "")
    get_filename_component(path ${one} DIRECTORY)
    if(EXISTS ${path}/ea.txt)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${path}/ea.txt)
        file(READ ${path}/ea.txt ea)
    endif()
    string(APPEND FD_BUILT_IN "{\"${folder}\", R\"game(${text})game\", R\"game(${ea})game\"},\n")
endforeach()
string(APPEND FD_BUILT_IN "{nullptr, nullptr, nullptr}};\n")
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fourthdown_games.cpp CONTENT "${FD_BUILT_IN}")

add_executable(fourthdown-server
    ${CMAKE_CURRENT_LIST_DIR}/fourthdown_server.cpp
    ${CMAKE_CURRENT_LIST_DIR}/games.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/fourthdown_games.cpp
    ${CMAKE_CURRENT_LIST_DIR}/discord.cpp
    ${CMAKE_CURRENT_LIST_DIR}/blaze.cpp
    ${CMAKE_CURRENT_LIST_DIR}/blaze_games.cpp
    ${CMAKE_CURRENT_LIST_DIR}/blaze_stats.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../live/live_proto.c)
target_include_directories(fourthdown-server PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/../live)
target_compile_features(fourthdown-server PRIVATE cxx_std_17 c_std_99)
if(WIN32)
    target_link_libraries(fourthdown-server PRIVATE ws2_32 iphlpapi winhttp)
    if(MSVC)
        # one file that runs anywhere, without the Visual C++ runtime
        set_property(TARGET fourthdown-server PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_definitions(fourthdown-server PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
else()
    find_package(Threads REQUIRED)
    find_package(CURL)
    target_link_libraries(fourthdown-server PRIVATE Threads::Threads)
    if(CURL_FOUND)
        target_link_libraries(fourthdown-server PRIVATE CURL::libcurl)
        target_compile_definitions(fourthdown-server PRIVATE FD_CURL)
    else()
        message(WARNING "libcurl was not found: the server is built without the Discord sign-in (Debian, Ubuntu: apt install libcurl4-openssl-dev)")
    endif()
    set_property(TARGET fourthdown-server PROPERTY CXX_EXTENSIONS ON)
    target_link_options(fourthdown-server PRIVATE -static-libstdc++ -static-libgcc)
endif()
