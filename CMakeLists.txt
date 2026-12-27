# Bazarish project (c) 2026
cmake_minimum_required(VERSION 3.20)
project(bazarish-bot CXX)


set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(BAZARISH_COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/common" CACHE PATH
    "Path to the bazarish common library repository")
set(BAZARISH_SERVER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bazarish-server" CACHE PATH
    "Path to the bazarish server repository")

# A host that embeds the bot's accounts brings its own common, built with the client core and the catalog node.
if(NOT TARGET bazarish_common)
    set(BAZARISH_WITH_CATALOG_NODE ON CACHE BOOL "Build the catalog node library" FORCE)
    add_subdirectory(${BAZARISH_COMMON_DIR} bazarish-common)
endif()
add_subdirectory(${BAZARISH_SERVER_DIR}/server-core bazarish-server-core)
add_subdirectory(${BAZARISH_SERVER_DIR}/server-service bazarish-server-service)
add_subdirectory(${BAZARISH_SERVER_DIR}/facade-http bazarish-facade-http)

find_package(Threads REQUIRED)
find_package(ICU REQUIRED COMPONENTS i18n uc data)

add_library(bazarish_bot_lib STATIC
    src/Account.cpp
    src/Backup.cpp
    src/CatalogHost.cpp
    src/Config.cpp
    src/HttpFace.cpp
    src/Admins.cpp
    src/Runtime.cpp
    src/Database.cpp
    src/FileRules.cpp
    src/GroupCopy.cpp
    src/GroupEngine.cpp
    src/GroupStore.cpp
    src/SeederEngine.cpp
    src/SeederStore.cpp
    src/NameRules.cpp
    src/PictureRules.cpp
    src/KeyboardRules.cpp
    src/LocalDelivery.cpp
    src/MenuRules.cpp
    src/Transcript.cpp
    src/Transfers.cpp
    src/ServerSide.cpp
    src/StateCheckpoint.cpp
    src/Settings.cpp
    src/SystemInfo.cpp
)
bazarish_stamp_version(bazarish_bot_lib)
target_include_directories(bazarish_bot_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(bazarish_bot_lib PRIVATE ${SQLCIPHER_INCLUDE_DIR})
target_link_libraries(bazarish_bot_lib PUBLIC
    Bazarish::Client bazarish_catalog_node bazarish_server_lib bazarish_service_lib bazarish_facade_lib bazarish_server_qr
    ICU::i18n ICU::uc ICU::data Threads::Threads)
target_compile_options(bazarish_bot_lib PRIVATE -Wall -Wextra -Werror)

if(NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()

add_executable(bazarish-bot src/Main.cpp)
target_link_libraries(bazarish-bot PRIVATE bazarish_bot_lib)
target_compile_options(bazarish-bot PRIVATE -Wall -Wextra -Werror)

enable_testing()

function(bazarish_bot_add_test name)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE bazarish_bot_lib bazarish_test_util)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

bazarish_bot_add_test(TestConfig)
target_compile_definitions(TestConfig PRIVATE BAZARISH_BOT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
bazarish_bot_add_test(TestAdmins)
bazarish_bot_add_test(TestSettings)
bazarish_bot_add_test(TestBotAccount)
bazarish_bot_add_test(TestTranscript)
bazarish_bot_add_test(TestGroupEngine)
bazarish_bot_add_test(TestSeederEngine)
bazarish_bot_add_test(TestNameRules)
bazarish_bot_add_test(TestPictureRules)
bazarish_bot_add_test(TestFileRules)
bazarish_bot_add_test(TestTransfers)
bazarish_bot_add_test(TestMenuRules)
bazarish_bot_add_test(TestKeyboardRules)
bazarish_bot_add_test(TestGroupCopy)
bazarish_bot_add_test(TestBackup)
bazarish_bot_add_test(TestAccountBundle)
bazarish_bot_add_test(TestCatalogHost)
bazarish_bot_add_test(TestAccountStorage)
bazarish_bot_add_test(TestServerSide)
bazarish_bot_add_test(TestLocalDelivery)
bazarish_bot_add_test(TestStateCheckpoint)
bazarish_bot_add_test(TestHttpFace)
target_compile_definitions(TestHttpFace PRIVATE BAZARISH_BOT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME WebTranslations
    COMMAND ${Python3_EXECUTABLE} ${BAZARISH_SERVER_DIR}/tools/check-web-i18n.py
        ${CMAKE_CURRENT_SOURCE_DIR}/web)
