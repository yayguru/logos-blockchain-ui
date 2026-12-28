cmake_minimum_required(VERSION 3.16)
project(BlockchainUiTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network RemoteObjects)

add_executable(poll_refresh_async_test
    poll_refresh_async_test.cpp
    mock_sdk/logos_object.h
    ../src/BlockchainBackend.cpp
    ../src/BlockchainBackend.h
    ../src/AccountsModel.cpp
    ../src/AccountsModel.h
    ../src/BlockModel.cpp
    ../src/BlockModel.h
    ../src/ClaimLedger.cpp
    ../src/ClaimLedger.h
    ../src/ClaimsModel.cpp
    ../src/ClaimsModel.h
    ../src/LezDepositIndex.cpp
    ../src/LezDepositIndex.h
    ../src/LezKeys.cpp
    ../src/LezKeys.h
    ../src/LezTransfer.cpp
    ../src/LezTransfer.h
    ../src/qrcodegen.cpp
    ../src/qrcodegen.hpp
)

qt6_add_repc_sources(poll_refresh_async_test
    ../src/BlockchainBackend.rep
)

target_include_directories(poll_refresh_async_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/mock_sdk
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(poll_refresh_async_test PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::RemoteObjects
)
