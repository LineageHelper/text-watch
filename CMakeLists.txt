cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(scanner LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(APP_VERSION "0.0.0" CACHE STRING "версия")
set(APP_REPO "" CACHE STRING "owner/repo для обновлений")

set(APP_WEBHOOK "" CACHE STRING "вебхук Discord")

find_package(Tesseract CONFIG REQUIRED)

# rus.traineddata (из tesseract-ocr/tessdata_fast) встраивается в exe
file(WRITE ${CMAKE_BINARY_DIR}/model.rc "1 ICON \"${CMAKE_SOURCE_DIR}/src/app.ico\"\nRUS RCDATA \"${CMAKE_SOURCE_DIR}/rus.traineddata\"\nENG RCDATA \"${CMAKE_SOURCE_DIR}/eng.traineddata\"\nEXAMPLE RCDATA \"${CMAKE_SOURCE_DIR}/src/example.png\"\n")

add_executable(scanner WIN32 src/main.cpp ${CMAKE_BINARY_DIR}/model.rc)
target_compile_definitions(scanner PRIVATE UNICODE _UNICODE APP_VERSION="${APP_VERSION}" APP_REPO="${APP_REPO}" APP_WEBHOOK="${APP_WEBHOOK}")
if(MSVC)
  target_compile_options(scanner PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
endif()
target_link_libraries(scanner PRIVATE Tesseract::libtesseract winhttp bcrypt gdiplus ole32 dwmapi uxtheme advapi32 gdi32 user32 shell32)
