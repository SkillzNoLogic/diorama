# CMake toolchain for WiniOS native (Unix-side) code: arm64 iPhoneOS, iOS 27.0+.
# Usage: cmake -DCMAKE_TOOLCHAIN_FILE=scripts/cmake/ios.toolchain.cmake ...
# Uses CMake's built-in iOS platform support (CMAKE_SYSTEM_NAME=iOS) with Xcode's
# clang; works with the Ninja and Makefile generators (no Xcode generator needed).
set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_SYSTEM_PROCESSOR arm64)
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "" FORCE)
set(CMAKE_OSX_DEPLOYMENT_TARGET "27.0" CACHE STRING "Minimum iOS version" FORCE)
set(WINIOS_IOS_TRIPLE "arm64-apple-ios27.0")

execute_process(COMMAND xcrun --sdk iphoneos --show-sdk-path
                OUTPUT_VARIABLE _winios_sdk OUTPUT_STRIP_TRAILING_WHITESPACE)
set(CMAKE_OSX_SYSROOT "${_winios_sdk}" CACHE PATH "iPhoneOS SDK" FORCE)

execute_process(COMMAND xcrun --sdk iphoneos -f clang
                OUTPUT_VARIABLE _winios_cc OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND xcrun --sdk iphoneos -f clang++
                OUTPUT_VARIABLE _winios_cxx OUTPUT_STRIP_TRAILING_WHITESPACE)
set(CMAKE_C_COMPILER   "${_winios_cc}")
set(CMAKE_CXX_COMPILER "${_winios_cxx}")
set(CMAKE_ASM_COMPILER "${_winios_cc}")
set(CMAKE_C_COMPILER_TARGET   "${WINIOS_IOS_TRIPLE}")
set(CMAKE_CXX_COMPILER_TARGET "${WINIOS_IOS_TRIPLE}")
set(CMAKE_ASM_COMPILER_TARGET "${WINIOS_IOS_TRIPLE}")

# We only produce static libs / dylibs that Xcode later signs; skip try_run & signing.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)

set(CMAKE_FIND_ROOT_PATH "${CMAKE_OSX_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
