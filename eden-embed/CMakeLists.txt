# Copied to <eden>/src/eden_embed/ by the PokeJohn workflow; add_subdirectory(eden_embed) is appended to src/CMakeLists.txt.
add_library(eden_embed SHARED
    eden_embed.cpp
    eden_embed.h
    ../yuzu_cmd/sdl_config.cpp
    ../yuzu_cmd/sdl_config.h
)
target_compile_definitions(eden_embed PRIVATE EDEN_EMBED_BUILD)
target_include_directories(eden_embed PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(eden_embed PRIVATE common core input_common frontend_common video_core network)
target_link_libraries(eden_embed PRIVATE SDL3::SDL3 OpenSSL::SSL OpenSSL::Crypto)
target_link_libraries(eden_embed PRIVATE ${PLATFORM_LIBRARIES} Threads::Threads)

add_executable(eden_embed_test WIN32 test_main.cpp)
target_link_libraries(eden_embed_test PRIVATE eden_embed shell32)
