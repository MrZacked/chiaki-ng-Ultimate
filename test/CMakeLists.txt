
add_library(munit "${CMAKE_CURRENT_SOURCE_DIR}/munit/munit.c")
target_include_directories(munit PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/munit")

# MinGW's tmpfile() fails in some Windows/MSYS environments. MUnit uses it
# only to buffer test stderr, so disable that optional capture on Windows.
if(WIN32)
	target_compile_definitions(munit PRIVATE MUNIT_NO_BUFFER)
endif()

set(CHIAKI_UNIT_SOURCES
				main.c
				http.c
				rpcrypt.c
				gkcrypt.c
				takion.c
				seqnum.c
				keystate.c
				feedback.c
				feedbacksender.c
				reorderqueue.c
				fec.c
				test_log.c
				test_log.h
				bitstream.c
				regist.c)

if(NOT CHIAKI_LIB_ENABLE_MBEDTLS)
	list(APPEND CHIAKI_UNIT_SOURCES aia.c)
endif()

if(CHIAKI_ENABLE_FFMPEG_DECODER)
	list(APPEND CHIAKI_UNIT_SOURCES ffmpegdecoder.c)
endif()

add_executable(chiaki-unit ${CHIAKI_UNIT_SOURCES})
add_test(NAME unit COMMAND chiaki-unit)

target_link_libraries(chiaki-unit chiaki-lib munit)

# Compile the actual receiver with outgoing network/event boundaries supplied
# by the fixture, so no live stream or socket is needed for loss regressions.
add_executable(chiaki-videoreceivertest videoreceiver.c ../lib/src/videoreceiver.c)
target_link_libraries(chiaki-videoreceivertest chiaki-lib munit)
add_test(NAME video-receiver COMMAND chiaki-videoreceivertest)
add_dependencies(chiaki-unit chiaki-videoreceivertest)

if(CHIAKI_ENABLE_GUI)
	find_package(Threads REQUIRED)
	add_executable(chiaki-framehandofftest ../gui/tools/framehandofftest.cpp)
	target_compile_features(chiaki-framehandofftest PRIVATE cxx_std_14)
	target_include_directories(chiaki-framehandofftest PRIVATE ../gui/include ../lib/include)
	target_link_libraries(chiaki-framehandofftest Threads::Threads)
	add_test(NAME frame-handoff COMMAND chiaki-framehandofftest)
	add_executable(chiaki-audiobuffertest ../gui/tools/audiobufferstatstest.cpp)
	target_include_directories(chiaki-audiobuffertest PRIVATE ../gui/include)
	add_test(NAME audio-buffer-stats COMMAND chiaki-audiobuffertest)
	# Workflows building the core regression target also build its GUI-boundary checks.
	add_dependencies(chiaki-unit chiaki-framehandofftest chiaki-audiobuffertest)
endif()

if(CHIAKI_ENABLE_FFMPEG_DECODER)
	target_link_libraries(chiaki-unit FFMPEG::avcodec FFMPEG::avutil)
	target_link_libraries(chiaki-videoreceivertest FFMPEG::avcodec FFMPEG::avutil)
endif()
