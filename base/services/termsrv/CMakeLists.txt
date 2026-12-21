# SPDX-License-Identifier: GPL-2.0-or-later
if(NOT ARCH MATCHES "^(amd64|i386|arm64|ia64)$")
    return()
endif()

# Build the server and certificate writer privately, leaving schannel unchanged.
set(tls_dir ${REACTOS_SOURCE_DIR}/dll/3rdparty/mbedtls)
set(tls_include ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs)
set(tls_sources _reactos_strsafe_wrapper.c aes.c aesni.c arc4.c asn1parse.c asn1write.c
    bignum.c blowfish.c camellia.c ccm.c cipher.c cipher_wrap.c ctr_drbg.c des.c dhm.c
    dsa.c ecdh.c ecdsa.c ecp.c ecp_curves.c entropy.c entropy_poll.c gcm.c hmac_drbg.c
    md.c md_wrap.c md2.c md4.c md5.c oid.c padlock.c pk.c pkcs12.c pkcs5.c pkparse.c
    pk_wrap.c pkwrite.c platform.c platform_util.c ripemd160.c rsa.c rsa_internal.c
    sha1.c sha256.c sha512.c ssl_ciphersuites.c ssl_cli.c ssl_srv.c ssl_tls.c timing.c
    x509.c x509_create.c x509_crt.c x509write_crt.c)
list(TRANSFORM tls_sources PREPEND "${tls_dir}/")
add_library(termsrv_tls STATIC ${tls_sources})
target_include_directories(termsrv_tls PUBLIC ${tls_include}/mbedtls ${tls_include})
target_compile_definitions(termsrv_tls PUBLIC MBEDTLS_SSL_SRV_C MBEDTLS_PK_WRITE_C
    MBEDTLS_X509_CREATE_C MBEDTLS_X509_CRT_WRITE_C)
target_compile_definitions(termsrv_tls PRIVATE MINGW_HAS_SECURE_API CRTDLL)
if(NOT MSVC)
    target_compile_options(termsrv_tls PRIVATE -Wno-pointer-sign -Wno-unused-function)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(termsrv_tls PRIVATE -Wno-tautological-constant-compare)
endif()
add_dependencies(termsrv_tls psdk)

set(logon_dir ${REACTOS_SOURCE_DIR}/boot/minwin/desktop)
set(rosapps ${REACTOS_SOURCE_DIR}/modules/rosapps)
add_executable(termsrv main.c transport.c standard.c rdp.c worker.c
    ${logon_dir}/mwlogon.c ${logon_dir}/mwlogon.rc ${logon_dir}/userprof.c ${logon_dir}/volume.c
    ${rosapps}/lib/vfdlib/vfdfat.c)
target_include_directories(termsrv PRIVATE ${logon_dir} ${rosapps}/include/vfd
    ${REACTOS_SOURCE_DIR}/dll/win32/msgina ${REACTOS_SOURCE_DIR}/win32ss/drivers/displays/rdpdisp)
set_module_type(termsrv win32gui UNICODE ENTRYPOINT wmainCRTStartup)
target_link_libraries(termsrv termsrv_tls smlib)
add_importlibs(termsrv ws2_32 advapi32 userenv bcrypt user32 gdi32 msvcrt kernel32 ntdll)
add_dependencies(termsrv psdk)
add_cd_file(TARGET termsrv DESTINATION reactos/system32 FOR all)

add_executable(qwinsta qwinsta.c)
set_module_type(qwinsta win32cui UNICODE)
add_importlibs(qwinsta wtsapi32 user32 msvcrt kernel32)
add_cd_file(TARGET qwinsta DESTINATION reactos/system32 FOR all)
