#!/usr/bin/env python3
"""Apply the desktop build's transforms to a staged AppleWin source tree.

Invoked by cmake/StageAppleWin.cmake after it copies the AppleWin subset into
core/applewin-generated. Ported from the Android app's
tools/applewin/build-applewin-core.sh, which does the same job for its NDK
build; the transforms are the same apart from the slirp/pcap one (see below).

Two properties every transform must keep:

  * Idempotent -- re-running against an already-patched tree is a no-op. The
    staging step re-runs whenever the source commit or this script changes,
    and CMake may re-configure at any time.
  * Anchored to exact text, and a HARD FAILURE when the anchor is missing.
    A silently skipped patch produces a build that links but does the wrong
    thing at runtime, which is far more expensive to find than a failed
    configure. If an anchor stops matching, AppleWin has moved and the pin in
    cmake/Dependencies.cmake needs revisiting along with the patch.

Files are read and written as UTF-8 with surrogateescape and newline="".
Python on Windows otherwise decodes the tree as cp1252 (a stray byte in the
firmware/resource tree kills the build) and rewrites every LF to CRLF on the
way out.
"""

import sys
from pathlib import Path


def fail(msg):
    sys.exit(f"patch-staged-tree.py: {msg}")


def patch(root, rel, transforms):
    p = root / rel
    if not p.is_file():
        fail(f"expected file missing: {rel}")
    # Explicit open() rather than Path.read_text(newline=...): the newline
    # argument only reached read_text in Python 3.13, and this has to run on
    # whatever interpreter the platform ships (Ubuntu 24.04 is on 3.12).
    with open(p, "r", encoding="utf-8", errors="surrogateescape",
              newline="") as fh:
        text = fh.read()
    for old, new in transforms:
        # Test the REPLACEMENT first, not the anchor.
        #
        # Several transforms here wrap their anchor rather than replacing it
        # (the Boost guard, the slot7 block, the Listener::start() guard), so
        # `old` is still a substring of the patched text. Checking the anchor
        # first would therefore re-apply them on every run -- nesting the
        # Boost if(), duplicating the slot7 registry entry -- and staging
        # re-runs whenever CMake re-configures.
        if new in text:
            continue
        if old not in text:
            fail(f"patch anchor not found in {rel}:\n---\n{old}\n---")
        text = text.replace(old, new, 1)
    with open(p, "w", encoding="utf-8", errors="surrogateescape",
              newline="") as fh:
        fh.write(text)


def apply_all(root):
    # -- 1-5: AppleWin assumes it is the top-level CMake project -------------
    # When we add it as a subdirectory, ${CMAKE_SOURCE_DIR} points at *our*
    # tree. Anchor the two such references to the staged tree instead.
    patch(root, "source/CMakeLists.txt", [
        (
            "include(${CMAKE_SOURCE_DIR}/source/slip.cmake)",
            "include(${CMAKE_CURRENT_SOURCE_DIR}/slip.cmake)",
        ),
        # Skip libslirp / libpcap on the desktop build.
        #
        # The Android script skips these because they do not exist for
        # Android. We skip them for a different reason: a Linux developer
        # almost certainly HAS libslirp installed (it is what you need to
        # build AppleWin natively), so pkg-config resolves it and
        # -lslirp -lglib-2.0 enters the link. That breaks the flatpak build
        # (undeclared), the macOS `otool -L` self-containment check and the
        # Windows import-table check -- all for the emulated Uthernet card,
        # which FujiNet does not use. With both unset, `appleii` falls back to
        # its dummy network backend (linux/duplicates/tfearch.cpp) and
        # Uthernet/slirp2 compile out.
        (
            "if (NOT WIN32)\n  pkg_search_module(SLIRP slirp)",
            "if (NOT WIN32 AND NOT FUJINET_GO_DESKTOP)\n  pkg_search_module(SLIRP slirp)",
        ),
        # pkg-config for zlib does not survive cross-compiling (MinGW) or the
        # macOS SDK; CMake's own module does.
        (
            "pkg_search_module(ZLIB REQUIRED zlib)",
            "find_package(ZLIB REQUIRED)",
        ),
        # Boost is header-only here and core/CMakeLists.txt has already
        # resolved it into Boost_INCLUDE_DIRS.
        (
            "find_package(Boost REQUIRED)",
            "if(NOT DEFINED Boost_INCLUDE_DIRS)\n  find_package(Boost REQUIRED)\nendif()",
        ),
        (
            "${CMAKE_SOURCE_DIR}/bin/APPLE2E.SYM ${CMAKE_SOURCE_DIR}/bin/A2_BASIC.SYM ${CMAKE_SOURCE_DIR}/bin/A2_DOS33.SYM2",
            "${CMAKE_CURRENT_SOURCE_DIR}/../bin/APPLE2E.SYM ${CMAKE_CURRENT_SOURCE_DIR}/../bin/A2_BASIC.SYM ${CMAKE_CURRENT_SOURCE_DIR}/../bin/A2_DOS33.SYM2",
        ),
    ])

    # -- 6: common2 also calls find_package(Boost REQUIRED) ------------------
    patch(root, "source/frontends/common2/CMakeLists.txt", [
        (
            "find_package(Boost REQUIRED)",
            "if(NOT DEFINED Boost_INCLUDE_DIRS)\n  find_package(Boost REQUIRED)\nendif()",
        ),
    ])

    # -- 7: getResourceFolder() must not throw when the path is absent ------
    # It canonicalises <exe dir>/ROOT_PATH, a build-relative path that only
    # exists in an AppleWin build tree. The throwing std::filesystem::canonical
    # overload aborts retro_load_game when it does not. ROMs come from the
    # embedded apple2roms map, not this folder (it only seeds g_sProgramDir for
    # debug symbols and printer output), so fall through to the cwd default.
    patch(root, "source/frontends/common2/gnuframe.cpp", [
        (
            "            const auto root = std::filesystem::canonical(executable.parent_path() / ROOT_PATH);\n"
            "            paths.push_back(root);",
            "            std::error_code ec;\n"
            "            const auto root = std::filesystem::canonical(executable.parent_path() / ROOT_PATH, ec);\n"
            "            if (!ec)\n"
            "            {\n"
            "                paths.push_back(root);\n"
            "            }",
        ),
    ])

    # -- 8-9: the SmartPort-over-SLIP Listener singleton ---------------------
    # GetCommandListener() is a process-global reused across emulator re-inits
    # (the user changing machine type). start() did
    # `listening_thread_ = std::thread(...)`, which std::terminate()s when
    # move-assigned over a still-joinable thread from the previous init ->
    # SIGABRT on the second machine switch. Make start() tear down any prior
    # listener, and stop() join whenever the thread is joinable.
    #
    # This is a genuine upstream bug; send it to FujiNetWIFI/AppleWin.
    patch(root, "source/devrelay/service/Listener.cpp", [
        (
            "void Listener::start()\n"
            "{\n"
            "\tis_listening_ = true;\n",
            "void Listener::start()\n"
            "{\n"
            "\t// [fujinet-go-apple2-desktop] The Listener is a process-global singleton\n"
            "\t// reused across emulator re-inits (machine-type change); tear down any\n"
            "\t// prior listener thread first so the std::thread move-assign can't\n"
            "\t// terminate.\n"
            "\tif (is_listening_ || listening_thread_.joinable())\n"
            "\t{\n"
            "\t\tstop();\n"
            "\t}\n"
            "\tis_listening_ = true;\n",
        ),
        (
            "\tif (is_listening_)\n"
            "\t{\n"
            "\t\t// Stop listener first, otherwise the PC might reboot too fast and be picked up\n"
            "\t\tis_listening_ = false;\n"
            "\t\tLogFileOutput(\"Listener::stop() ... joining listener until it stops\\n\");\n"
            "\t\tlistening_thread_.join();",
            "\tis_listening_ = false;\n"
            "\tif (listening_thread_.joinable())\n"
            "\t{\n"
            "\t\t// Stop listener first, otherwise the PC might reboot too fast and be picked up\n"
            "\t\tLogFileOutput(\"Listener::stop() ... joining listener until it stops\\n\");\n"
            "\t\tlistening_thread_.join();",
        ),
    ])

    # -- 10: build the libretro frontend as a STATIC library -----------------
    # The session calls retro_* directly (there is no RetroArch here), so it
    # links whole into libapple2session -- matching adam's single-core model.
    patch(root, "source/frontends/libretro/CMakeLists.txt", [
        (
            "add_library(applewin_libretro SHARED",
            "add_library(applewin_libretro STATIC",
        ),
    ])

    # -- 11-12: expose the SmartPort-over-SLIP card in the core registry ----
    # Slot 7 is the bootable SmartPort/HDD slot the //e autostart scans before
    # the Disk][ in slot 6, so placing FujiNet there boots its CONFIG directly.
    # The card is also offered in Slot 5. The session selects it through the
    # "applewin_slot7" core option, which makes the core insert
    # CT_SmartPortOverSlip and start its Listener on TCP 1985 for the
    # in-process FujiNet runtime to dial into.
    patch(root, "source/frontends/libretro/retroregistry.cpp", [
        (
            '                    {"SAM/DAC", CT_SAM},\n'
            '                },',
            '                    {"SAM/DAC", CT_SAM},\n'
            '                    {"FujiNet", CT_SmartPortOverSlip},\n'
            '                },',
        ),
        (
            '        {\n'
            '            {\n'
            '                "video_mode",',
            '        {\n'
            '            {\n'
            '                "slot6",\n'
            '                "Card in Slot 6",\n'
            '                CATEGORY_SYSTEM,\n'
            '                {\n'
            '                    {"Disk II", CT_Disk2},\n'
            '                    {"Empty", CT_Empty},\n'
            '                },\n'
            '            },\n'
            '            "Configuration\\\\Slot 6",\n'
            '            REGVALUE_CARD_TYPE, // reset required\n'
            '        },\n'
            '        {\n'
            '            {\n'
            '                "slot7",\n'
            '                "Card in Slot 7",\n'
            '                CATEGORY_SYSTEM,\n'
            '                {\n'
            '                    {"Empty", CT_Empty},\n'
            '                    {"Hard Disk", CT_GenericHDD},\n'
            '                    {"FujiNet", CT_SmartPortOverSlip},\n'
            '                },\n'
            '            },\n'
            '            "Configuration\\\\Slot 7",\n'
            '            REGVALUE_CARD_TYPE, // reset required\n'
            '        },\n'
            '        {\n'
            '            {\n'
            '                "video_mode",',
        ),
    ])

    # -- 13: start the SmartPort-over-SLIP listener when the card is inserted
    # THIS IS THE PATCH THAT MAKES FUJINET WORK AT ALL.
    #
    # Nothing in the libretro frontend ever starts the listener. Upstream it
    # is started from LoadConfiguration() (source/Utilities.cpp) and from the
    # Windows property sheet -- and the libretro frontend calls neither: it
    # builds its own registry and machine, so LoadConfiguration() is dead code
    # here. The card's own constructor only logs. The result is that FujiNet
    # dials 127.0.0.1:1985 forever and nothing ever answers.
    #
    # Starting it from the card constructor is the right place regardless of
    # frontend: inserting the card is exactly when its listener should come
    # up, and patch 8/9 above already makes start() safe to call over a
    # previous listener (machine-type changes re-insert the card).
    #
    # Send this upstream to FujiNetWIFI/AppleWin.
    # The listener binds the address the session sets through
    # apple2host_set_slip_listener() (the "Use external FujiNet" field), else
    # the Listener's default. The two globals are defined with the other fngo_
    # hooks in patch 16.
    patch(root, "source/SmartPortOverSlip.cpp", [
        (
            "SmartPortOverSlip::SmartPortOverSlip(const UINT slot) : Card(CT_SmartPortOverSlip, slot)\n",
            "// [fujinet-go-apple2-desktop] Set by apple2host_set_slip_listener().\n"
            "extern \"C\" char fngo_sp_listen_host[64];\n"
            "extern \"C\" int fngo_sp_listen_port;\n"
            "\n"
            "SmartPortOverSlip::SmartPortOverSlip(const UINT slot) : Card(CT_SmartPortOverSlip, slot)\n",
        ),
        (
            '\tLogFileOutput("SmartPortOverSlip ctor, slot: %d\\n", slot);',
            '\tLogFileOutput("SmartPortOverSlip ctor, slot: %d\\n", slot);\n'
            '\n'
            '\t// [fujinet-go-apple2-desktop] Bring the SLIP listener up with the\n'
            '\t// card. The libretro frontend never calls LoadConfiguration(),\n'
            '\t// which is where upstream starts it, so without this nothing ever\n'
            '\t// listens and FujiNet retries forever.\n'
            '\tauto &listener = GetCommandListener();\n'
            '\tlistener.Initialize(fngo_sp_listen_host[0] ? std::string(fngo_sp_listen_host)\n'
            '\t                                           : listener.default_listener_address,\n'
            '\t                    fngo_sp_listen_port ? static_cast<uint16_t>(fngo_sp_listen_port)\n'
            '\t                                        : listener.default_port,\n'
            '\t                    listener.default_response_timeout);\n'
            '\tlistener.set_start_on_init(true);\n'
            '\tlistener.start();',
        ),
    ])

    # -- embed resources without xxd ----------------------------------------
    # add_resources() shells out to `xxd -i in > out`. xxd is part of vim and
    # is absent from the GNOME/KDE flatpak SDKs (which also have no network to
    # fetch it) and from a default MSYS2 install; the shell redirection needs
    # a shell, which a native Windows cmake does not give it either. Python is
    # already a hard build dependency, so use it instead. The command comes in
    # as APPLE2_XXD_I_COMMAND, set by core/CMakeLists.txt.
    patch(root, "resource/CMakeResources.cmake", [
        (
            "      COMMAND xxd -i ${in_f_bin} > ${out_f_cpp}\n",
            "      COMMAND ${APPLE2_XXD_I_COMMAND} ${in_f_bin} ${out_f_cpp}\n",
        ),
    ])

    # -- MinGW portability: std::memcpy needs <cstring> ---------------------
    # Both SmartPort files call std::memcpy without including <cstring>. On
    # Linux and macOS it arrives transitively through libstdc++'s headers; on
    # MinGW it does not, and the build fails with "'memcpy' is not a member of
    # 'std'". PORTING.md predicts exactly this class of gap for a target whose
    # device tree has never been compiled for Windows.
    #
    # Send this upstream to FujiNetWIFI/AppleWin.
    for _f in ("source/SmartPortOverSlip.cpp", "source/DummySmartport.cpp"):
        patch(root, _f, [
            (
                "#include <iomanip>\n",
                "#include <iomanip>\n"
                "#include <cstring> // [fujinet-go-apple2-desktop] std::memcpy on MinGW\n",
            ),
        ])

    # -- 14: bind the SLIP listener to loopback, not every interface --------
    # Upstream defaults to 0.0.0.0, which for a desktop app means the Apple
    # II's SmartPort bus -- an unauthenticated block-device channel -- is
    # reachable from the network. Our FujiNet runtime lives in this same
    # process and connects over loopback, so there is nothing to gain by
    # listening more widely.
    #
    # It has to be the DEFAULT that changes, not just the Initialize() call
    # above: LoadConfiguration() re-initialises the listener from this same
    # default when the registry carries no address (which it never does in the
    # libretro frontend), and whichever runs last wins.
    patch(root, "source/devrelay/service/Listener.h", [
        (
            '\tstd::string default_listener_address = "0.0.0.0";',
            '\tstd::string default_listener_address = "127.0.0.1";',
        ),
    ])

    # -- 15: sample-doubling bug in the libretro speaker mixer --------------
    # When a generator's ring-buffer Read wraps it returns two segments;
    # writeAudio mixes them with two mixBuffer() calls, but `ptr` is passed by
    # value so the second (wrapped) segment is written back at buffer.data()
    # instead of after the first. mixBuffer does *ptr += ..., so the segments
    # sum on top of each other every ring wrap (~16384 frames) -- an audible
    # ~2.7Hz "gallop" over any tone. Offset the second segment by the first's
    # length.
    #
    # Upstream libretro-AppleWin bug; drop this once it is fixed there.
    patch(root, "source/frontends/libretro/rdirectsound.cpp", [
        (
            "                mixBuffer(generator, lpvAudioPtr1, dwAudioBytes1, ptr);\n"
            "                mixBuffer(generator, lpvAudioPtr2, dwAudioBytes2, ptr);",
            "                mixBuffer(generator, lpvAudioPtr1, dwAudioBytes1, ptr);\n"
            "                mixBuffer(generator, lpvAudioPtr2, dwAudioBytes2,\n"
            "                          ptr + dwAudioBytes1 / sizeof(int16_t));",
        ),
    ])

    # -- 16: the debugger's FujiNet trace ------------------------------------
    # Every request the card sends over SLIP, and its reply (or the timeout),
    # goes to a hook the debugger's FujiNet tab records. send_request runs on
    # the emulator thread (the card) and on the Listener thread (its INIT scan
    # when FujiNet connects), so whatever the hook calls must lock.
    #
    # The hook and the device count are defined HERE because Listener.h only
    # compiles with slip.cmake's DEV_RELAY_SLIP / SLIP_PROTOCOL_NET, which are
    # directory-scoped to the staged source/ tree. core/applewin/apple2_host.cpp
    # only declares them.
    patch(root, "source/devrelay/service/Requestor.cpp", [
        (
            "uint8_t Requestor::request_number_ = 0;\n",
            "std::atomic<uint8_t> Requestor::request_number_{0};\n"
            "\n"
            "// [fujinet-go-apple2-desktop] The debugger's FujiNet trace (kind 0 a\n"
            "// request, 1 its reply, 2 no reply in time) and the device count for its\n"
            "// link status. See core/applewin/apple2_host.cpp.\n"
            "extern \"C\" {\n"
            "void (*fngo_sp_trace_hook)(int kind, uint8_t seq, const uint8_t *buf, size_t len) = nullptr;\n"
            "int fngo_sp_device_count(void) { return GetCommandListener().get_total_device_count(); }\n"
            "\n"
            "// Where the card's Listener binds (patch 17); empty/0 = the default.\n"
            "char fngo_sp_listen_host[64] = \"\";\n"
            "int fngo_sp_listen_port = 0;\n"
            "}\n",
        ),
        (
            "\t// Send the serialized request\n"
            "\tconnection->send_data(request.serialize());\n",
            "\t// Send the serialized request\n"
            "\tconst std::vector<uint8_t> request_data = request.serialize();\n"
            "\tif (fngo_sp_trace_hook && !request_data.empty())\n"
            "\t\tfngo_sp_trace_hook(0, request_data[0], request_data.data(), request_data.size());\n"
            "\tconnection->send_data(request_data);\n",
        ),
        (
            "\tif (!response_data)\n"
            "\t{\n"
            "\t\tstd::cerr << \"Requestor::send_request timeout",
            "\tif (fngo_sp_trace_hook)\n"
            "\t{\n"
            "\t\tif (response_data)\n"
            "\t\t\tfngo_sp_trace_hook(1, request.get_request_sequence_number(), response_data->data(), response_data->size());\n"
            "\t\telse\n"
            "\t\t\tfngo_sp_trace_hook(2, request.get_request_sequence_number(), nullptr, 0);\n"
            "\t}\n"
            "\tif (!response_data)\n"
            "\t{\n"
            "\t\tstd::cerr << \"Requestor::send_request timeout",
        ),
    ])

    # -- 18: the debugger's data-access hook ----------------------------------
    # AppleWin's running CPU loops (Cpu6502, Cpu6502_altRW, Cpu65C02,
    # Cpu65C02_altRW) have no way to see a data read or write, which the
    # debugger's READ/WRITE breakpoints need. READ(addr)/WRITE(value) are the
    # macros every instruction's data access goes through (opcode and operand
    # fetches, stack pushes/pulls and indirect-pointer fetches use other
    # macros, so they are not seen), so wrap them:
    #   fngo_dbg_access(addr, value, write)
    # runs after a read has fetched its value and BEFORE a write stores its,
    # so the engine can still read the byte a write replaces. The cost with no
    # read/write breakpoint is one null-pointer test per data access. The
    # stepping/heatmap variants (MODE_STEPPING) are left alone: the session
    # never leaves MODE_RUNNING.
    patch(root, "source/CPU.cpp", [
        (
            "// 6502 & no debugger\n"
            "#define READ(addr) _READ_WITH_IO_F8xx(addr)\n"
            "#define WRITE(value) _WRITE_WITH_IO_F8xx(value)\n",
            "// [fujinet-go-apple2-desktop] The debugger's data-access hook (see\n"
            "// tools/applewin/patch-staged-tree.py, patch 18). Null unless a READ or\n"
            "// WRITE breakpoint exists.\n"
            "extern \"C\" { void (*fngo_dbg_access)(uint16_t addr, uint8_t value, int write) = nullptr; }\n"
            "static __forceinline BYTE FngoRd(WORD a, BYTE v)\n"
            "{\n"
            "\tif (fngo_dbg_access) fngo_dbg_access(a, v, 0);\n"
            "\treturn v;\n"
            "}\n"
            "static __forceinline void FngoWr(WORD a, BYTE v)\n"
            "{\n"
            "\tif (fngo_dbg_access) fngo_dbg_access(a, v, 1);\n"
            "}\n"
            "\n"
            "// 6502 & no debugger\n"
            "#define READ(addr) FngoRd(addr, _READ_WITH_IO_F8xx(addr))\n"
            "#define WRITE(value) { FngoWr(addr, (BYTE)(value)); _WRITE_WITH_IO_F8xx(value) }\n",
        ),
        (
            "// 6502 & no debugger & alt read/write support\n"
            "#define CPU_ALT\n"
            "#define READ(addr) _READ_ALT(addr)\n"
            "#define WRITE(value) _WRITE_ALT(value)\n",
            "// 6502 & no debugger & alt read/write support\n"
            "#define CPU_ALT\n"
            "#define READ(addr) FngoRd(addr, _READ_ALT(addr))\n"
            "#define WRITE(value) { FngoWr(addr, (BYTE)(value)); _WRITE_ALT(value) }\n",
        ),
        (
            "// 65C02 & no debugger\n"
            "#define READ(addr) _READ(addr)\n"
            "#define WRITE(value) _WRITE(value)\n",
            "// 65C02 & no debugger\n"
            "#define READ(addr) FngoRd(addr, _READ(addr))\n"
            "#define WRITE(value) { FngoWr(addr, (BYTE)(value)); _WRITE(value) }\n",
        ),
        (
            "// 65C02 & no debugger & alt read/write support\n"
            "#define CPU_ALT\n"
            "#define READ(addr) _READ_ALT(addr)\n"
            "#define WRITE(value) _WRITE_ALT(value)\n",
            "// 65C02 & no debugger & alt read/write support\n"
            "#define CPU_ALT\n"
            "#define READ(addr) FngoRd(addr, _READ_ALT(addr))\n"
            "#define WRITE(value) { FngoWr(addr, (BYTE)(value)); _WRITE_ALT(value) }\n",
        ),
    ])

    # -- 19: the two halves of retro_run that the stepped path still needs ----
    # While the debugger engine is engaged the session steps the CPU itself
    # (apple2host_step_instruction) instead of calling retro_run(), which
    # would otherwise skip everything retro_run does around the CPU: variable
    # and input polling before, the screen and the audio after. ourGame lives
    # in an anonymous namespace, so these are defined next to it.
    patch(root, "source/frontends/libretro/libretro.cpp", [
        (
            "void retro_run(void)\n"
            "{\n"
            "    ourGame->updateVariables();\n"
            "    ourGame->processInputEvents();\n"
            "    ourGame->executeOneFrame();\n"
            "    GetFrame().VideoPresentScreen();\n"
            "    ourGame->writeAudio(ra2::Game::FPS, ra2::Game::SAMPLE_RATE, ra2::Game::CHANNELS);\n"
            "}\n",
            "void retro_run(void)\n"
            "{\n"
            "    ourGame->updateVariables();\n"
            "    ourGame->processInputEvents();\n"
            "    ourGame->executeOneFrame();\n"
            "    GetFrame().VideoPresentScreen();\n"
            "    ourGame->writeAudio(ra2::Game::FPS, ra2::Game::SAMPLE_RATE, ra2::Game::CHANNELS);\n"
            "}\n"
            "\n"
            "// [fujinet-go-apple2-desktop] retro_run() split for the debugger's stepped\n"
            "// path (patch 19): the part before the CPU runs, and the audio after it.\n"
            "// (The screen is GetFrame().VideoPresentScreen(), reachable from the host.)\n"
            "extern \"C\" void fngo_run_begin(void)\n"
            "{\n"
            "    if (!ourGame) return;\n"
            "    ourGame->updateVariables();\n"
            "    ourGame->processInputEvents();\n"
            "}\n"
            "\n"
            "extern \"C\" void fngo_run_audio(void)\n"
            "{\n"
            "    if (!ourGame) return;\n"
            "    ourGame->writeAudio(ra2::Game::FPS, ra2::Game::SAMPLE_RATE, ra2::Game::CHANNELS);\n"
            "}\n",
        ),
    ])

    # -- 18: the Listener's device map, shared safely -------------------------
    # The map is filled by the listener thread's INIT scan, emptied by each
    # connection's read thread, and read by the emulator thread. The IIgs core
    # polls it while the scan runs (its boot waits for FujiNet), so it needs a
    # lock, and the count must stay 0 until the scan is over: a request sent
    # into the middle of one would race it for the reply. Also wake every
    # 200 ms, not 2 s, to see a stop (a machine switch waits for it), and give
    # up waiting for a connection that will not be used.
    patch(root, "source/devrelay/service/Listener.h", [
        (
            "\tstd::map<uint8_t, ConnectionInfo> connection_info_map_;\n",
            "\tstd::map<uint8_t, ConnectionInfo> connection_info_map_;\n"
            "\t// [fujinet-go-apple2-desktop] guards the map; scanning_: an INIT scan runs\n"
            "\tmutable std::mutex map_mutex_;\n"
            "\tstd::atomic<bool> scanning_{false};\n",
        ),
        ("\tbool is_listening_;\n", "\tstd::atomic<bool> is_listening_;\n"),
        ("#include <cstdint>\n#include <functional>", "#include <atomic>\n#include <cstdint>\n#include <functional>"),
    ])
    patch(root, "source/devrelay/service/Listener.cpp", [
        (
            "{ connection_info_map_[host_id] = info; }",
            "\n{\n\tstd::lock_guard<std::mutex> lock(map_mutex_);\n\tconnection_info_map_[host_id] = info;\n}",
        ),
        (
            "{ return static_cast<uint8_t>(connection_info_map_.size()); }",
            "\n{\n\tif (scanning_) return 0;\n\tstd::lock_guard<std::mutex> lock(map_mutex_);\n"
            "\treturn static_cast<uint8_t>(connection_info_map_.size());\n}",
        ),
        (
            "\t\ttimeout.tv_sec = 2;\n\t\ttimeout.tv_usec = 0;\n",
            "\t\ttimeout.tv_sec = 0;\n\t\ttimeout.tv_usec = 200000;\n",
        ),
        (
            "\t\tcreate_connection(new_socket);\n",
            "\t\tscanning_ = true;\n\t\tcreate_connection(new_socket);\n\t\tscanning_ = false;\n",
        ),
        (
            "\twhile (!conn->is_connected())\n\t{\n",
            "\twhile (!conn->is_connected())\n\t{\n"
            "\t\tif (!is_listening_) return;\n"
            "\t\tstd::this_thread::sleep_for(std::chrono::milliseconds(1));\n",
        ),
        (
            "\t\twhile (connection_info_map_.find(host_id) != connection_info_map_.end())\n"
            "\t\t{\n\t\t\thost_id++;\n\t\t}\n",
            "\t\t{\n\t\t\tstd::lock_guard<std::mutex> lock(map_mutex_);\n"
            "\t\t\twhile (connection_info_map_.find(host_id) != connection_info_map_.end())\n"
            "\t\t\t\thost_id++;\n\t\t}\n",
        ),
        (
            "\t\tfor (auto &pair : connection_info_map_)\n",
            "\t\t// Each closing connection takes itself out of the map: walk a copy.\n"
            "\t\tstd::map<uint8_t, ConnectionInfo> closing;\n"
            "\t\t{\n\t\t\tstd::lock_guard<std::mutex> lock(map_mutex_);\n"
            "\t\t\tclosing = connection_info_map_;\n\t\t}\n"
            "\t\tfor (auto &pair : closing)\n",
        ),
        (
            "\tconnection_info_map_.clear();\n",
            "\t{\n\t\tstd::lock_guard<std::mutex> lock(map_mutex_);\n"
            "\t\tconnection_info_map_.clear();\n\t}\n",
        ),
        (
            "\tstd::pair<uint8_t, std::shared_ptr<Connection>> result;\n\n",
            "\tstd::pair<uint8_t, std::shared_ptr<Connection>> result;\n\n"
            "\tstd::lock_guard<std::mutex> lock(map_mutex_);\n",
        ),
        (
            "\tstd::vector<std::pair<uint8_t, Connection *>> connections;\n",
            "\tstd::vector<std::pair<uint8_t, std::shared_ptr<Connection>>> connections;\n"
            "\tstd::lock_guard<std::mutex> lock(map_mutex_);\n",
        ),
        (
            "void Listener::connection_closed(Connection *connection)\n{\n",
            "void Listener::connection_closed(Connection *connection)\n{\n"
            "\tstd::lock_guard<std::mutex> lock(map_mutex_);\n",
        ),
    ])

    # -- 19: FujiNet going away in the middle of a call -----------------------
    # A power cycle restarts FujiNet while the Apple II runs, and may be asking
    # it for a block. Upstream then uses a freed Connection, or none, or waits
    # ten seconds for a reply that cannot come. Hold the Connection for as long
    # as it is used, and answer "no reply" as soon as it has closed.
    patch(root, "source/devrelay/service/Listener.h", [
        (
            "\tstd::vector<std::pair<uint8_t, Connection *>> get_all_connections() const;\n",
            "\tstd::vector<std::pair<uint8_t, std::shared_ptr<Connection>>> get_all_connections() const;\n",
        ),
    ])
    patch(root, "source/devrelay/service/Listener.cpp", [
        (
            "std::vector<std::pair<uint8_t, Connection *>> Listener::get_all_connections() const\n",
            "std::vector<std::pair<uint8_t, std::shared_ptr<Connection>>> Listener::get_all_connections() const\n",
        ),
        (
            "connections.emplace_back(kv.first, kv.second.connection.get());",
            "connections.emplace_back(kv.first, kv.second.connection);",
        ),
        (
            "Requestor::send_request(request, id_and_connection.second);",
            "Requestor::send_request(request, id_and_connection.second.get());",
        ),
        # It may have closed during the scan, after its read thread had already
        # taken it out of the map.
        (
            "\t\tif (still_scanning)\n\t\t\tdevice_id++;\n\t}\n",
            "\t\tif (still_scanning)\n\t\t\tdevice_id++;\n\t}\n"
            "\tif (!conn->is_connected()) connection_closed(conn.get());\n",
        ),
    ])
    patch(root, "source/devrelay/service/Connection.h", [
        (
            "{ is_connected_ = is_connected; }",
            "\n\t{\n"
            "\t\t{\n\t\t\tstd::lock_guard<std::mutex> lock(data_mutex_);\n"
            "\t\t\tis_connected_ = is_connected;\n\t\t}\n"
            "\t\tdata_cv_.notify_all();\n\t}",
        ),
    ])
    patch(root, "source/devrelay/service/Connection.cpp", [
        (
            "\tif (!data_cv_.wait_for(lock, timeout, [this, request_id]() { return data_map_.count(request_id) > 0; }))\n",
            "\tdata_cv_.wait_for(lock, timeout, [this, request_id]() { return data_map_.count(request_id) > 0 || !is_connected_; });\n"
            "\tif (data_map_.count(request_id) == 0)\n",
        ),
    ])
    patch(root, "source/devrelay/service/Requestor.cpp", [
        (
            "\t// Send the serialized request\n",
            "\tif (!connection || !connection->is_connected()) return nullptr;\n\n"
            "\t// Send the serialized request\n",
        ),
        # The scan and the machine both number requests, on their own threads.
        (
            "\tconst uint8_t current_number = request_number_;\n"
            "\trequest_number_ = (request_number_ + 1) % 256;\n"
            "\treturn current_number;\n",
            "\treturn request_number_++;\n",
        ),
    ])
    patch(root, "source/devrelay/service/Requestor.h", [
        ("\tstatic uint8_t request_number_;\n", "\tstatic std::atomic<uint8_t> request_number_;\n"),
        ("#include <memory>\n", "#include <atomic>\n#include <memory>\n"),
    ])
    patch(root, "source/SmartPortOverSlip.cpp", [
        (
            "\tconst auto &status_data = response->get_data();\n",
            "\tif (!response)\n\t{\n"
            "\t\tregs.a = 0x27;\n\t\tregs.x = 0;\n\t\tregs.y = 0;\n"
            "\t\treturn;\n\t}\n"
            "\tconst auto &status_data = response->get_data();\n",
        ),
    ])


def main():
    # cmake/StageAppleWin.cmake hashes this file into .source-info (with
    # file(SHA256)) so that editing the transforms above re-stages, not just
    # moving the pin in cmake/Dependencies.cmake.
    if len(sys.argv) != 2:
        fail("usage: patch-staged-tree.py <staged-applewin-root>")

    root = Path(sys.argv[1])
    if not (root / "source/frontends/libretro/libretro.cpp").is_file():
        fail(f"{root} does not look like a staged AppleWin tree")
    apply_all(root)


if __name__ == "__main__":
    main()
