cmake_minimum_required(VERSION 3.18)
project(snes9xpp_net LANGUAGES C CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_SHARED_LIBS OFF)
# Use the same algorithms and record format as the Win32 build.
foreach(option IN ITEMS
    WOLFSSL_TLS13
    WOLFSSL_DTLS
    WOLFSSL_DTLS13
    WOLFSSL_DTLS_MTU
    WOLFSSL_CURVE25519
    WOLFSSL_MLKEM
    WOLFSSL_PQC_HYBRIDS
    WOLFSSL_AESGCM
    WOLFSSL_SHA384
    WOLFSSL_CHACHA
    WOLFSSL_POLY1305
    WOLFSSL_KEYGEN
    WOLFSSL_CERTGEN
    WOLFSSL_OPENSSLEXTRA
    WOLFSSL_SESSION_TICKET
    WOLFSSL_SNI
    WOLFSSL_IP_ALT_NAME
    WOLFSSL_SYS_CA_CERTS
    WOLFSSL_TICKET_NONCE_MALLOC
)
    set(${option} yes CACHE STRING "" FORCE)
endforeach()
foreach(option IN ITEMS
    WOLFSSL_INSTALL
    WOLFSSL_EXAMPLES
    WOLFSSL_CRYPT_TESTS
    WOLFSSL_ASM
    WOLFSSL_X86_64_BUILD_ASM
    WOLFSSL_TLSV12
    WOLFSSL_OLD_TLS
    WOLFSSL_SSLV3
    WOLFSSL_TLSV10
    WOLFSSL_AESCBC
    WOLFSSL_ARC4
    WOLFSSL_DES3
    WOLFSSL_DSA
)
    set(${option} no CACHE STRING "" FORCE)
endforeach()

add_subdirectory(../third_party/wolfssl wolf EXCLUDE_FROM_ALL)
find_package(Threads REQUIRED)
add_library(s9net STATIC api.cpp directory.cpp netutil.cpp rollback.cpp
    session.cpp socket.cpp tls.cpp udp.cpp ../win32/kaillera_game_names.cpp)
target_compile_features(s9net PRIVATE cxx_std_14)
target_compile_definitions(s9net PRIVATE SNES9XPP_HAVE_WOLFSSL)
target_link_libraries(s9net PUBLIC wolfssl Threads::Threads)
if(APPLE)
    target_link_libraries(s9net PUBLIC "-framework Security" "-framework CoreFoundation")
endif()
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    add_executable(net_test EXCLUDE_FROM_ALL ../tests/net_test.cpp)
    target_compile_definitions(net_test PRIVATE SNES9XPP_HAVE_WOLFSSL)
    target_include_directories(net_test PRIVATE ..)
    target_link_libraries(net_test PRIVATE s9net)
endif()
