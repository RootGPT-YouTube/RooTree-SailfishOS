cmake_minimum_required(VERSION 3.21)
project(harbour-rootree VERSION 0.9.10 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick DBus)
# anteprime: GStreamer (video) e poppler (PDF) di sistema, pacchetti standard Jolla
find_package(PkgConfig REQUIRED)
pkg_check_modules(MEDIA REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 poppler-cpp)
# il lettore video hardware (0.9.9, preso da RooTheater): il decoder del telefono
# (droidmedia), l'audio con PulseAudio, il disegno senza copie con EGL/GLES
pkg_check_modules(DROID REQUIRED IMPORTED_TARGET droidmedia libpulse-simple egl glesv2)

# ffmpeg 7.0.2 statico e PIC di RooTheater (scripts/build-ffmpeg.sh là: LGPL,
# senza encoder): legge i contenitori per il decoder del telefono e decodifica
# l'audio. Non sta in questo repository: le librerie si prendono dalla cartella
# di RooTheater accanto (vedi NOTICE.md per i sorgenti corrispondenti).
set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../RooTheater/ffmpeg" CACHE PATH "ffmpeg di RooTheater (include/ e <arch>/lib/)")
set(FFMPEG_ARCH "aarch64" CACHE STRING "aarch64 o armv7hl")
set(FFMPEG_LIB "${FFMPEG_DIR}/${FFMPEG_ARCH}/lib")
if(NOT EXISTS "${FFMPEG_LIB}/libavformat.a")
    message(FATAL_ERROR "manca ${FFMPEG_LIB}/libavformat.a (ffmpeg di RooTheater)")
endif()

# il nucleo Rust lo compila tools/build.sh prima di cmake (cargo fuori da sb2)
set(RUST_LIB_DIR "" CACHE PATH "cartella di librootree_core.a e cxxbridge/")
if(NOT EXISTS "${RUST_LIB_DIR}/librootree_core.a")
    message(FATAL_ERROR "manca ${RUST_LIB_DIR}/librootree_core.a: lanciare tools/build.sh")
endif()

# niente qt_add_qml_module né risorse compilate per ora: sotto sb2 qmlcachegen
# e rcc lasciano file con permessi 000 (vedi RooTitanium/packaging/qt612); il
# QML si legge da file, accanto al binario
qt_add_executable(harbour-rootree
    src/main.cpp
    src/foldermodel.cpp src/foldermodel.h
    src/filesystem.cpp src/filesystem.h
    src/jobmanager.cpp src/jobmanager.h
    src/opener.cpp src/opener.h
    src/searchmodel.cpp src/searchmodel.h
    src/remotes.cpp src/remotes.h
    src/syncs.cpp src/syncs.h
    src/thumbnailer.cpp src/thumbnailer.h
    src/videoplayer.cpp src/videoplayer.h
    src/pdf.cpp src/pdf.h
    src/droid/droidcodec.cpp src/droid/droidcodec.h
    src/droid/droidcodecbackend.cpp src/droid/droidcodecbackend.h
    src/droid/droidvideosink.cpp src/droid/droidvideosink.h
    src/qtrust.h
)
target_include_directories(harbour-rootree PRIVATE "${RUST_LIB_DIR}/cxxbridge" "${FFMPEG_DIR}/include")
target_link_libraries(harbour-rootree PRIVATE
    Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::DBus
    PkgConfig::MEDIA
    PkgConfig::DROID
    # ffmpeg statico: l'ordine conta (chi usa prima di chi è usato)
    "${FFMPEG_LIB}/libavformat.a" "${FFMPEG_LIB}/libavcodec.a" "${FFMPEG_LIB}/libswresample.a" "${FFMPEG_LIB}/libavutil.a"
    "${RUST_LIB_DIR}/librootree_core.a"
    # quelle che chiede la libreria statica di Rust (cargo --print native-static-libs)
    gcc_s util rt pthread m dl
    # SFTP (libssh2 nel nucleo): OpenSSL 3 e zlib di sistema
    ssl crypto z
)

# i simboli dell'ffmpeg statico restano nostri: niente scontri con un libavcodec
# di sistema caricato da qualche plugin (RooTheater l'ha visto con Gecko)
target_link_options(harbour-rootree PRIVATE "-Wl,--exclude-libs,ALL")
