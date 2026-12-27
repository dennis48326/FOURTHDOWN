# The game's side of our server instead of Xbox Live, for every game (README.md). A port's CMakeLists.txt:
#   include(<here>/live.cmake)
#   target_sources(<game> PRIVATE ${LIVE_SOURCES})
#   target_include_directories(<game> PRIVATE ${LIVE_DIR})
#   target_link_libraries(<game> PRIVATE ${LIVE_LIBRARIES})
set(LIVE_DIR ${CMAKE_CURRENT_LIST_DIR})
set(LIVE_SOURCES
    ${LIVE_DIR}/live_game.c     # the game's settings
    ${LIVE_DIR}/live_proto.c    # what game and server say to each other (the server has it too)
    ${LIVE_DIR}/live_link.c     # the connection to the server
    ${LIVE_DIR}/live_discord.c  # the launcher's Discord sign-in
    ${LIVE_DIR}/net_link.c)     # the connection between two copies of the game
set(LIVE_LIBRARIES ws2_32 iphlpapi winhttp)
