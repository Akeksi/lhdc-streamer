cmake_minimum_required(VERSION 3.16)
project(lhdc_streamer C)

set(CMAKE_C_STANDARD 99)
set(BT ${CMAKE_SOURCE_DIR}/third_party/btstack)
set(LHDC ${CMAKE_SOURCE_DIR}/third_party/lhdcv5-encoder)

# --- LHDC v5 encoder (C port of the AOSP Rust encoder, Apache-2.0)
file(GLOB LHDC_SOURCES ${LHDC}/src/*.c)
add_library(lhdcv5_enc STATIC ${LHDC_SOURCES})
target_include_directories(lhdcv5_enc PUBLIC ${LHDC}/include PRIVATE ${LHDC}/src)
if (NOT MSVC)
    target_compile_options(lhdcv5_enc PRIVATE -O2 -ffp-contract=off)
    target_link_libraries(lhdcv5_enc PUBLIC m)
else()
    target_compile_options(lhdcv5_enc PRIVATE /O2 /fp:precise)
endif()

# --- BTstack (Classic only, A2DP source)
set(BTSTACK_SOURCES
    ${BT}/src/btstack_crypto.c
    ${BT}/src/btstack_linked_list.c
    ${BT}/src/btstack_memory.c
    ${BT}/src/btstack_memory_pool.c
    ${BT}/src/btstack_run_loop.c
    ${BT}/src/btstack_run_loop_base.c
    ${BT}/src/btstack_tlv.c
    ${BT}/src/btstack_util.c
    ${BT}/src/hci.c
    ${BT}/src/hci_cmd.c
    ${BT}/src/hci_dump.c
    ${BT}/src/hci_event.c
    ${BT}/src/l2cap.c
    ${BT}/src/l2cap_signaling.c
    ${BT}/src/ad_parser.c
    ${BT}/src/classic/a2dp.c
    ${BT}/src/classic/a2dp_source.c
    ${BT}/src/classic/avdtp.c
    ${BT}/src/classic/avdtp_acceptor.c
    ${BT}/src/classic/avdtp_initiator.c
    ${BT}/src/classic/avdtp_source.c
    ${BT}/src/classic/avdtp_util.c
    ${BT}/src/classic/avrcp.c
    ${BT}/src/classic/avrcp_controller.c
    ${BT}/src/classic/avrcp_target.c
    ${BT}/src/classic/avrcp_browsing.c
    ${BT}/src/classic/btstack_link_key_db_tlv.c
    ${BT}/src/classic/sdp_client.c
    ${BT}/src/classic/sdp_client_rfcomm.c
    ${BT}/src/classic/rfcomm.c
    ${BT}/src/classic/sdp_server.c
    ${BT}/src/classic/sdp_util.c
    ${BT}/platform/windows/btstack_run_loop_windows.c
    ${BT}/platform/windows/btstack_stdin_windows.c
    ${BT}/platform/windows/btstack_tlv_windows.c
    ${BT}/platform/windows/hci_dump_windows_fs.c
    ${BT}/platform/windows/hci_transport_h2_winusb.c
    ${BT}/chipset/realtek/btstack_chipset_realtek.c
    ${BT}/src/btstack_ltv_builder.c
    ${BT}/src/le-audio/le_audio_util.c
)
foreach(f ${BTSTACK_SOURCES})
    if (NOT EXISTS ${f})
        list(REMOVE_ITEM BTSTACK_SOURCES ${f})
    endif()
endforeach()
add_library(btstack STATIC ${BTSTACK_SOURCES})
target_include_directories(btstack PUBLIC ${CMAKE_SOURCE_DIR}/src ${BT}/src ${BT}/platform/windows ${BT}/chipset/realtek)
# Cross-compiling from Linux: MinGW headers are lower-case, BTstack includes <Windows.h> etc.
if (CMAKE_HOST_UNIX)
    target_include_directories(btstack PUBLIC ${CMAKE_SOURCE_DIR}/cmake/case-shim)
endif()

# --- the streamer
add_executable(lhdc_streamer
    src/main.c
    src/lhdc_streamer.c
    src/lhdc_a2dp.c
    src/wasapi_capture.c
    src/oppo_ctrl.c
    src/tray.c
    src/update.c
    src/prefs.c
    src/usb_radio.c
    src/mtk_fw.c
    src/intel_fw.c
    src/driver_wizard.c
    src/app.rc
)
target_link_libraries(lhdc_streamer btstack lhdcv5_enc setupapi winusb ole32 winmm advapi32 shell32 user32 gdi32 msimg32 urlmon wininet winhttp)
if (MINGW)
    target_link_options(lhdc_streamer PRIVATE -static)
endif()
