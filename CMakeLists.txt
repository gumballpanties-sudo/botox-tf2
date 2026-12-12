cmake_minimum_required(VERSION 3.16)
project(botox)

# C++20: the aim tree (src/hacks/aim) uses std::format, designated initialisers,
# concepts and <ranges>. botox's own sources are C++17-clean and build fine at 20.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/src/dependencies/imgui)
set(MH_DIR    ${CMAKE_SOURCE_DIR}/src/dependencies/minhook)

# ==== aimbot ==================================================================================
# src/hacks/aim: aim.cpp/.h (init, config, menu tab), hooks.cpp (every aim engine hook), and
#   sdk/ (its own engine SDK layer), aimbot/ (targeting, per-weapon aim, backtrack, crits, no
#   spread), sim/ (prediction, movement + projectile sim, ticks), movement/ (rocket jump, pogo,
#   fan jump), visuals/ (chams, esp, hud bits on that SDK). It includes botox's single copy of
#   ImGui and MinHook directly -- two ImGui builds in one DLL would be an ODR violation.
set(AIM_DIR ${CMAKE_SOURCE_DIR}/src/hacks/aim)

# Each MAKE_HOOK registers itself at static-init time and Aim_Init installs all of them, so a
# new one must not target anything botox already hooks (MinHook: one hook per target).
file(GLOB_RECURSE AIM_SRC CONFIGURE_DEPENDS ${AIM_DIR}/*.cpp)
# project-local core-only freetype (no png/brotli/bz2/zlib) -- global vcpkg untouched
set(FREETYPE_STATIC_DIR "${CMAKE_SOURCE_DIR}/vcpkg_local/x64-windows-static")
# .gitignore drops *.lib, so a fresh clone has the headers but not the lib: say so here, not at link time
if(NOT EXISTS "${FREETYPE_STATIC_DIR}/lib/freetype.lib")
    message(FATAL_ERROR "freetype.lib missing from vcpkg_local/x64-windows-static/lib -- see BUILDING.md step 4")
endif()

# Edge WebView2 SDK (NuGet Microsoft.Web.WebView2 1.0.4191.47, src/dependencies/webview2/VERSION.txt),
# web on surface's browser engine. Static loader: LoadLibrary injection sets up TLS, so nothing ships
# next to the dll (botox csgo embeds an x86 loader dll only because its manual map has no TLS).
set(WEBVIEW2_DIR ${CMAKE_SOURCE_DIR}/src/dependencies/webview2)
if(NOT EXISTS "${WEBVIEW2_DIR}/lib/x64/WebView2LoaderStatic.lib")
    message(FATAL_ERROR "WebView2LoaderStatic.lib missing from src/dependencies/webview2/lib/x64 -- NuGet Microsoft.Web.WebView2 build/native/x64")
endif()
# Own target: C++/WinRT window capture + the WebView2 COM headers, kept out of the dll's /O1 /GL TUs.
add_library(wv2host STATIC src/hacks/web/webview2host.cpp)
target_compile_definitions(wv2host PRIVATE _WIN32_WINNT=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(wv2host PRIVATE /bigobj)
target_link_libraries(wv2host PUBLIC ${WEBVIEW2_DIR}/lib/x64/WebView2LoaderStatic.lib windowsapp ole32 user32)
set_target_properties(wv2host PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(botox SHARED
    src/dllmain.cpp
    src/hooks/netvars.cpp
    src/hacks/visuals/visuals.cpp
    src/hacks/visuals/lagres.cpp
    src/render/render.cpp
    src/render/dpi.cpp
    src/hacks/screen/colorcorrect.cpp
    src/hacks/screen/bloom.cpp
    src/hacks/screen/screenfx.cpp
    src/hacks/screen/ssao.cpp
    src/hacks/screen/dof.cpp
    src/hacks/screen/frameblend.cpp
    src/hacks/hud/killfeed.cpp
    src/hacks/hud/killfeed_custom.cpp   # custom killfeed (fpsoverlay port), icon sheets in dependencies/data/killfeed
    src/hacks/hud/crosshair.cpp
    src/hacks/hud/watermark.cpp
    src/hacks/hud/watermark_styles.cpp
    src/hacks/misc/boot_screen.cpp
    src/hacks/hud/mediaplayer.cpp
    src/hacks/misc/game_events.cpp
    src/hacks/hud/hitmarker.cpp
    src/hacks/misc/killeffects.cpp
    src/hacks/misc/killeffects_world.cpp
    src/hacks/misc/misc_overlays.cpp
    src/hacks/hud/points.cpp
    src/hacks/hud/spectator_list.cpp
    src/hacks/misc/discord_ex.cpp
    src/hacks/misc/minesweeper.cpp
    src/hacks/misc/game_extras.cpp
    src/hacks/misc/names.cpp
    src/hacks/menu/menu_misc.cpp
    src/hacks/hud/indicators.cpp
    src/hacks/hud/multihud.cpp
    src/hacks/menu/menu.cpp
    src/hacks/menu/config.cpp
    src/hooks/thread.cpp
    src/hacks/movement/prediction.cpp
    src/hacks/movement/movement.cpp
    src/hacks/menu/menu_movement.cpp
    src/hacks/network/netregion.cpp
    src/hacks/network/equipregion.cpp
    src/hacks/network/mmfix.cpp
    src/hacks/network/netbuf.cpp
    src/hacks/hud/scoreboard.cpp
    src/hooks/crashlog.cpp
    src/hacks/visuals/skins.cpp
    src/hacks/visuals/hats.cpp
    src/hacks/visuals/hats_inv.cpp
    src/hacks/visuals/skinshare.cpp
    src/hacks/visuals/flipworld.cpp
    src/hacks/movement/detections.cpp
    src/hacks/movement/recorder.cpp
    src/hacks/menu/menu_movement_extra.cpp
    src/hacks/menu/menu_visuals_esp.cpp
    src/hacks/menu/menu_aimbot.cpp
    src/hacks/menu/menu_lua.cpp
    src/hacks/lua/lua.cpp
    src/hacks/lua/lua_dih.cpp
    src/hacks/lua/lua_api.cpp
    src/dependencies/lua/lua_unity.cpp
    src/hacks/screen/screenfx_passes.cpp
    src/hacks/visuals/world_fx.cpp
    src/hacks/visuals/world_fx2.cpp
    src/hacks/visuals/world_fx3.cpp
    src/hacks/menu/menu_visuals_world.cpp
    src/hacks/visuals/reflections.cpp
    src/hacks/visuals/mc_world.cpp
    src/hacks/menu/menu_visuals_screenfx.cpp
    src/hacks/screen/aspect_stretch.cpp
    src/hacks/screen/vgui_stretch.cpp   # aspect ratio stretch hud / crosshair on tf2's own vgui
    src/hacks/screen/res_spoof.cpp      # resolution spoofer (botox resolution_spoof.cpp)
    src/hacks/hud/gif_tex.cpp
    src/hacks/hud/avatar_cache.cpp
    src/hacks/hud/class_icons.cpp # esp class icons: scoreboard .vtf -> d3d texture
    src/hacks/screen/blur_rect.cpp
    src/hacks/hud/hud_extra.cpp   # fov circle, net graph, hud fonts
    src/hacks/hud/radar.cpp       # csgo radar (game thread half: aim/visuals/radar_aim.cpp, globbed)
    src/hacks/menu/fonts.cpp
    src/hacks/visuals/lsd_chams.cpp
    src/hacks/visuals/player_stencil.cpp
    src/hacks/visuals/esp_preview_tex.cpp
    src/hacks/visuals/rear_mirror.cpp
    src/hacks/web/websurface.cpp   # web on surface (botox hacks/web), engine in wv2host
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_impl_dx9.cpp
    ${IMGUI_DIR}/imgui_impl_win32.cpp
    ${IMGUI_DIR}/freetype/imgui_freetype.cpp
    ${MH_DIR}/hde/hde64.c
    ${MH_DIR}/buffer.c
    ${MH_DIR}/hook.c
    ${MH_DIR}/trampoline.c
    ${AIM_SRC}
)

target_include_directories(botox PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${IMGUI_DIR}
    ${MH_DIR}
    "${FREETYPE_STATIC_DIR}/include"
)

target_link_directories(botox PRIVATE
    "${FREETYPE_STATIC_DIR}/lib"
    "$<$<CONFIG:Debug>:${FREETYPE_STATIC_DIR}/debug/lib>"
)

target_link_libraries(botox PRIVATE
    d3d9
    winmm
    user32
    gdi32
    dwmapi
    psapi
    ws2_32   # netbuf.cpp: getsockopt/setsockopt on the engine's udp socket
    wv2host  # web on surface: Edge WebView2 engine (src/hacks/web/webview2host.cpp)
    optimized freetype debug freetyped
)

target_compile_definitions(botox PRIVATE
    _WIN32_WINNT=0x0A00
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    # IMGUI_ENABLE_FREETYPE lives in imconfig.h -- defining here too = C4005 spam
    # the aim tree expects these two from the build system.
    _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR
    __CONFIGURATION__="botox"
    __PLATFORM__="x64"
)

# The aimbot is the hot path (projectile sim, movement sim, bone setup). botox's global
# /O1 /Os is a size choice for the visual features; build the aim tree for speed.
# lua bindings sit on the aim SDK (I:: interfaces, entity layout): same forced prefix as the aim tree.
set_source_files_properties(src/hacks/lua/lua_api.cpp PROPERTIES
    COMPILE_OPTIONS "/FI${AIM_DIR}/sdk/prefix.h;/bigobj"
)
# vendored lua 5.4.7 (onelua.c compiled as c++): warnings are upstream's
set_source_files_properties(src/dependencies/lua/lua_unity.cpp PROPERTIES
    COMPILE_OPTIONS "/W0"
)

set_source_files_properties(${AIM_SRC} PROPERTIES
    COMPILE_OPTIONS "/FI${AIM_DIR}/sdk/prefix.h;/bigobj;$<$<CONFIG:Release>:/O2>"
)

# Size opt: /O1 favor size, /GL+LTCG whole-program, strip unused w/ /OPT:REF+ICF
# /MP = parallel cl per source. Pure build-time, no codegen change; movement.cpp is a
# separate cl invocation anyway (its own /O2 below) so it overlaps the rest of the TUs.
target_compile_options(botox PRIVATE
    /MP
    $<$<CONFIG:Release>:/O1 /Os /GL /Gy /Gw>
)

# ...except the engine-prediction sim -- the one genuinely hot loop here, so hot it runs
# on a per-cmd clock + sim budget (k_cmdSimCap) with a reserve fenced off for AirStuck.
# Compiling THAT for size directly costs sims per tick, which is the resource the feature
# logic is rationing. /O2 (speed) on these files only. prediction.cpp is the dih107 split
# of the same sim core (Pred_Simulate, snapshots) and lost this override when it moved.
set_source_files_properties(src/hacks/movement/movement.cpp src/hacks/movement/prediction.cpp PROPERTIES
    COMPILE_OPTIONS "$<$<CONFIG:Release>:/O2>"
)
# /MAP: crash.log prints every frame as `module+0xRVA`, and the dll loads at a random base, so
# botox.dll's own offsets are only readable against the link map. Costs nothing at runtime and
# ships nothing extra -- build\Release\botox.map stays next to the dll.
target_link_options(botox PRIVATE
    $<$<CONFIG:Release>:/OPT:REF /OPT:ICF /LTCG /MAP>
)

set_target_properties(botox PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    OUTPUT_NAME "botox"
    PREFIX ""
    SUFFIX ".dll"
)

set(CMAKE_GENERATOR_PLATFORM x64 CACHE STRING "" FORCE)

# tests/ is gitignored: a fresh clone builds the dll only
if(EXISTS "${CMAKE_SOURCE_DIR}/tests")

# Gate test for minesweeper rules (src/hacks/misc/minesweeper.h, same file as botox csgo): presets + custom
# board mine counts, safe first click, flood fill, chord, win/lose, clamps.
# Build + run: cmake --build build --config Release --target minesweeper_test && build\Release\minesweeper_test.exe
add_executable(minesweeper_test tests/minesweeper_test.cpp)

# Gate test for flip world's engine-free math + cl_flipviewmodels hold (header-only, no game).
# Build + run: cmake --build build --config Release --target flipworld_test && build\Release\flipworld_test.exe
add_executable(flipworld_test tests/flipworld_test.cpp)

# Gate test for the auto backstab's engine-free math (src/hacks/aim/aimbot/bs_math.h): the server's own
# knife test as ground truth, Monte Carlo calibration of the odds, swing order, lerp, snapshot track.
# Build + run: cmake --build build --config Release --target backstab_test && build\Release\backstab_test.exe
add_executable(backstab_test tests/backstab_test.cpp)

# Gate test for the backtrack window (src/hacks/aim/aimbot/backtrack_math.h): every record botox's window calls
# usable must pass the TF2 server's own lag comp tick check, over a ping / interp / tick rate sweep.
# Build + run: cmake --build build --config Release --target backtrack_test && build\Release\backtrack_test.exe
add_executable(backtrack_test tests/backtrack_test.cpp)

# Gate test for fake movement anti-snag (src/hacks/movement/fm_slide.h): box-world hull traces, lip step,
# seam slide, crease/tall wall/ceiling/startsolid must NOT move.
# Build + run: cmake --build build --config Release --target fmslide_test && build\Release\fmslide_test.exe
add_executable(fmslide_test tests/fmslide_test.cpp)

# Gate test for the steer key heading pick (src/hacks/movement/surf_steer.h + surf_corner.h, botox 1:1).
# Build + run: cmake --build build --config Release --target surfsteer_test && build\Release\surfsteer_test.exe
add_executable(surfsteer_test tests/surfsteer_test.cpp)

# Gate test for the steer key's outside corner (src/hacks/movement/surf_corner.h) on TF2 physics: ride a seam round a wall's end.
# Build + run: cmake --build build --config Release --target surfcorner_test && build\Release\surfcorner_test.exe
add_executable(surfcorner_test tests/surfcorner_test.cpp)
# Gate test for the steer key at the end of a ride (src/hacks/movement/surf_end.h): real plr_hightower corner, nothing may fall off.
# Build + run: cmake --build build --config Release --target surfend_test && build\Release\surfend_test.exe
add_executable(surfend_test tests/surfend_test.cpp)

# Gate test for the route calculator core (src/hacks/movement/routesim.h): TF2 z physics vs the SDK and vs
# hops recorded in game, and the combo search vs a brute force.
# Build + run: cmake --build build --config Release --target routesim_test && build\Release\routesim_test.exe
add_executable(routesim_test tests/routesim_test.cpp)

# Gate test + fuzzer for the Oct-2026 ClipVelocity patch (sv_wallbug 0): SDK TryPlayerMove over a convex-brush
# box-trace model, both clip builds side by side. `fuzz [N] [seed]` prints which geometry still zeroes a fall.
# Build + run: cmake --build build --config Release --target wallbug_fuzz_test && build\Release\wallbug_fuzz_test.exe
add_executable(wallbug_fuzz_test tests/wallbug_fuzz_test.cpp)

# Gate test for fake movement seam gate (src/hacks/movement/fm_seam.h): box/wedge brushes, seam window.
# Build + run: cmake --build build --config Release --target fmseam_test && build\Release\fmseam_test.exe
add_executable(fmseam_test tests/fmseam_test.cpp)

# Gate test for the CS:GO viewmodel bob/lower/dip port (src/hacks/visuals/vm_csgo.h, shared w/ fpsoverlay).
# Build + run: cmake --build build --config Release --target vmcsgo_test && build\Release\vmcsgo_test.exe
add_executable(vmcsgo_test tests/vmcsgo_test.cpp)

# Gate test for the CS:GO sniper scope port (src/hacks/visuals/scope_csgo.h, shared w/ fpsoverlay).
# Build + run: cmake --build build --config Release --target scopecsgo_test && build\Release\scopecsgo_test.exe
add_executable(scopecsgo_test tests/scopecsgo_test.cpp)

# Gate test for the edge bug stance filter (src/hacks/movement/eb_stance.h): which of the search's run
# shapes "ducked only" / "stand only" may latch.
# Build + run: cmake --build build --config Release --target ebstance_test && build\Release\ebstance_test.exe
add_executable(ebstance_test tests/ebstance_test.cpp)

# Gate test for the jumpbug look-ahead (routesim.h rs::JumpbugWillHit): the gate AutoJumpbug asks
# before it may hold the crouch, checked against a hand-written replay of the same bind.
# Build + run: cmake --build build --config Release --target jbpredict_test && build\Release\jbpredict_test.exe
add_executable(jbpredict_test tests/jbpredict_test.cpp)

# Gate test for the PS assist's double jump aim (psdash.h psd::AimSpeed): the horizontal speed
# the dash cmd writes so the hull is over the seam when the arc falls back through its height.
# Build + run: cmake --build build --config Release --target psdash_test && build\Release\psdash_test.exe
add_executable(psdash_test tests/psdash_test.cpp)

# Gate test for pixeljump's seam height test (pjseam.h pjs::SeamHit = heroin FUN_18007dcc0).
# Build + run: cmake --build build --config Release --target pjseam_test && build\Release\pjseam_test.exe
add_executable(pjseam_test tests/pjseam_test.cpp)

# Gate test for the media player's cover art geometry (src/hacks/hud/mp_art.h): the scale +
# centre crop handed to winrt's BitmapTransform, including the rect-out-of-bounds case that
# would throw inside the decode and silently kill the art.
# Build + run: cmake --build build --config Release --target mediaplayer_test && build\Release\mediaplayer_test.exe
add_executable(mediaplayer_test tests/mediaplayer_test.cpp)

# Gate test for the media player's waveform bands (src/hacks/hud/audio_bands.h, botox verbatim) and
# lyrics pure half (src/hacks/hud/mp_lyrics.h: lrclib json read, LRC parse, url encode, row window).
# Build + run: powershell -NoProfile -File tools/locked_build.ps1 -Target mpaudio_test && build\Release\mpaudio_test.exe
add_executable(mpaudio_test tests/mpaudio_test.cpp)

# Gate test for misc HUD's pure logic (src/hacks/misc/misc_util.h): ehandle decode (spectator
# list), discord IPC JSON escaping, and the shared fade-fraction math.
# Build + run: cmake --build build --config Release --target misc_util_test && build\Release\misc_util_test.exe
add_executable(misc_util_test tests/misc_util_test.cpp)

# Gate test for game's pure halves (src/hacks/misc/game_pure.h): SayText2/SayText reads, chat
# line pick, TF2 colour strip, gtx JSON accept rule, steam profile xml, split_cvars.
# Build + run: powershell -NoProfile -File tools/locked_build.ps1 -Target gamepure_test && build\Release\gamepure_test.exe
add_executable(gamepure_test tests/gamepure_test.cpp)

# Gate test for custom names' pure half (src/hacks/misc/names_pure.h): ';' list pick, trim,
# cycle wrap, timer step + clock rewind.
# Build + run: powershell -NoProfile -File tools/locked_build.ps1 -Target names_test && build\Release\names_test.exe
add_executable(names_test tests/names_test.cpp)

# Gate test for hud assets' gif frame math (src/hacks/hud/gif_frame.h): frame-index-from-time
# with variable per-frame delays and infinite loop wrap.
# Build + run: cmake --build build --config Release --target giftex_test && build\Release\giftex_test.exe
add_executable(giftex_test tests/giftex_test.cpp)

# Gate test for the custom killfeed's icon pick / sheet lookup / crop math (src/hacks/hud/killfeed_custom_pure.h).
# Build + run: cmake --build build --config Release --target kfcustom_test && build\Release\kfcustom_test.exe
add_executable(kfcustom_test tests/kfcustom_test.cpp)

# Gate test for the custom killfeed's game-time clock (src/hacks/hud/animclock.h, fpsoverlay 1:1):
# host_framerate / host_timescale / demo_timescale gating, pause, stall clamp.
# Build + run: cmake --build build --config Release --target animclock_test && build\Release\animclock_test.exe
add_executable(animclock_test tests/animclock_test.cpp)

# Gate test for the VTF top mip decoder (src/hacks/hud/vtf_decode.h) the esp class icons load with.
# Build + run: cmake --build build --config Release --target vtfdecode_test && build\Release\vtfdecode_test.exe
add_executable(vtfdecode_test tests/vtfdecode_test.cpp)

# Gate test for hud's pure logic (src/hacks/hud/hud_math.h): net graph warn grades + stock
# position, interwebz sniper crosshair band.
# Build + run: cmake --build build --config Release --target hudmath_test && build\Release\hudmath_test.exe
add_executable(hudmath_test tests/hudmath_test.cpp)

# Gate test for the csgo target id timers (src/hacks/hud/targetid_pure.h): the panorama
# crosshair's enemy red -- 0.4 s hover delay, 0.2 s hold, swap, clock reset, DistanceToRay.
# Build + run: cmake --build build --config Release --target targetid_test && build\Release\targetid_test.exe
add_executable(targetid_test tests/targetid_test.cpp)

# Gate test for the csgo radar's pure halves (src/hacks/hud/radar_pure.h): nav mesh reader on a
# synthetic v16 / TF sub-version 2 file, overview fit, CS:GO radar transforms, icon states, shading.
# Build + run: cmake --build build --config Release --target radar_test && build\Release\radar_test.exe
add_executable(radar_test tests/radar_test.cpp)

# Gate test for wm's watermark pure halves (src/hacks/hud/wm_pure.h): imgur url rewrite,
# fnv-1a cache name, utf8 truncate, gif-next-to-watermark placement.
# Build + run: cmake --build build --config Release --target wmpure_test && build\Release\wmpure_test.exe
add_executable(wmpure_test tests/wmpure_test.cpp)

# Gate test for hud assets' avatar cache arithmetic (src/hacks/hud/avatar_pure.h): friendsID ->
# steamid64, and the RGBA->BGRA swizzle before a d3d9 upload.
# Build + run: cmake --build build --config Release --target avatar_cache_test && build\Release\avatar_cache_test.exe
add_executable(avatar_cache_test tests/avatar_cache_test.cpp)

# Gate test for bloom's numbers (src/hacks/screen/shaders/fx_bloom_*.hlsl and the fxc output beside them):
# gaussian weights, the knee, the radius -> pass count map, and whether the compiled headers
# still match the shaders (nothing at build time compiles hlsl, so a stale .h ships silently).
# Build + run: cmake --build build --config Release --target bloom_test && build\Release\bloom_test.exe
add_executable(bloom_test tests/bloom_test.cpp)
target_compile_definitions(bloom_test PRIVATE BLOOM_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/hacks/screen/shaders")

# Gate test for frame blending's maths (src/hacks/screen/fbmath.h): the reprojection identities a
# wall and a running player have to satisfy, the bone conversion, and the shutter raised as a
# screw motion. Also catches an fx_fb_*.hlsl edited without rerunning fxc, and a shader rebuilt
# with different constant registers than frameblend.cpp uploads to.
# Build + run: cmake --build build --config Release --target fbmath_test && build\Release\fbmath_test.exe
add_executable(fbmath_test tests/fbmath_test.cpp)
target_compile_definitions(fbmath_test PRIVATE FB_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/hacks/screen/shaders")

# Gate test for the aspect ratio overlay stretch math (src/hacks/screen/aspect_stretch_math.h).
add_executable(aspect_stretch_test tests/aspect_stretch_test.cpp)

# Gate test for the vgui stretch math (src/hacks/screen/vgui_stretch_math.h): layout width, the
# tick's change plan, cursor round trips, the render context matrix op order, crosshair names.
add_executable(vgui_stretch_test tests/vgui_stretch_test.cpp)

# Gate test for the resolution spoofer math (src/hacks/screen/res_spoof_math.h): botox target size,
# aspect gates, halving chain, net graph height, menu list.
add_executable(res_spoof_test tests/res_spoof_test.cpp)

# Gate test for the dpi scale math (src/render/dpi_math.h, botox render.cpp 1:1): pivot, shown <->
# layout round trips a panel drag relies on, anchored edges, the 1:1 window slide.
# Build + run: cmake --build build --config Release --target dpi_test && build\Release\dpi_test.exe
add_executable(dpi_test tests/dpi_test.cpp)

# Gate test for the texture graveyard (src/render/deferred_release.h): swapped-out textures outlive
# the lists that bind them. Build + run: cmake --build build --config Release --target deferred_release_test && build\Release\deferred_release_test.exe
add_executable(deferred_release_test tests/deferred_release_test.cpp)

# Gate test for the strafe air-accel math (src/hacks/movement/airlean.h): the closed-form best-gain and
# free-turn wish angles vs a brute-force sweep of the same AirAccelerate tick.
# Build + run: cmake --build build --config Release --target airlean_test && build\Release\airlean_test.exe
add_executable(airlean_test tests/airlean_test.cpp)

# Gate test for the botox-style texture bug's wallstrafe math (src/hacks/movement/texturebug_wallstrafe.h):
# best along-wall gain vs brute force, aligned wish lands the asked normal delta, owned move replay.
# Build + run: cmake --build build --config Release --target tbws_test && build\Release\tbws_test.exe
add_executable(tbws_test tests/tbws_test.cpp)

# Gate test for the low fps viewmodel (src/hacks/visuals/viewmodel_fps.h): camera-space hold
# round-trips exactly, a held pose rides the moved camera, the step cadence matches the rate.
# Build + run: cmake --build build --config Release --target vmfps_test && build\Release\vmfps_test.exe
add_executable(vmfps_test tests/vmfps_test.cpp)

# Gate test for Movement tricks' pure decisions (src/hacks/movement/movement_ex_pure.h): hsw sign,
# delay hop's tick gate, long jump's adaptive-cancel reasons.
# Build + run: cmake --build build --config Release --target movementex_test && build\Release\movementex_test.exe
add_executable(movementex_test tests/movementex_test.cpp)

# Gate test for auto goomba timing (src/hacks/movement/goomba_pure.h): rise closed form, contact
# tick, fire/prime gate, never-miss sweep.
# Build + run: cmake --build build --config Release --target goomba_test && build\Release\goomba_test.exe
add_executable(goomba_test tests/goomba_test.cpp)

# Gate test for the demo air pogo (src/hacks/aim/movement/airpogo_pure.h): push inverse, release plan,
# step indexing, and whole chains in a toy server (latency, launch noise, step jitter) staying up 20 s.
# Build + run: cmake --build build --config Release --target airpogo_test && build\Release\airpogo_test.exe
add_executable(airpogo_test tests/airpogo_test.cpp)

# Gate test for full back speed (src/hacks/aim/movement/fullback_pure.h): flip keeps the wish, dodges the
# 0.9 back clamp in a toy WalkMove, choke plan never sends a flipped cmd.
# Build + run: cmake --build build --config Release --target fullback_test && build\Release\fullback_test.exe
add_executable(fullback_test tests/fullback_test.cpp)

# Gate test for auto bounce pure math (src/hacks/movement/autobounce_pure.h): clip/bhop crop/ttc/air step.
# Build + run: cmake --build build --config Release --target autobounce_test && build\Release\autobounce_test.exe
add_executable(autobounce_test tests/autobounce_test.cpp)
# Gate test for Edge skip's pure decisions (src/hacks/movement/movement_edge_pure.h): edge skip's
# duck gate, blockbot's head-mode wish + strafe sign.
# Build + run: cmake --build build --config Release --target movementedge_test && build\Release\movementedge_test.exe
add_executable(movementedge_test tests/movementedge_test.cpp)

# Gate test for the pixel surf indicator rule (src/hacks/movement/ps_surf.h): surf vs air stuck vs
# texture bug vs a hull wedged on a crate, all of which pin vz at -halfgrav identically.
# Build + run: cmake --build build --config Release --target pssurf_test && build\Release\pssurf_test.exe
add_executable(pssurf_test tests/pssurf_test.cpp)

# Gate test for the botox air stuck / pixel surf pure math (src/hacks/movement/airstuck_pure.h): the
# stamp rotation that carries a proven pin into the sent view, tick scaling, the clarity grid
# step, the along-wall strafe yaw and the surf-pin test.
# Build + run: cmake --build build --config Release --target airstuck_test && build\Release\airstuck_test.exe
add_executable(airstuck_test tests/airstuck_test.cpp)

# Gate test for the botox wall climb pure math (src/hacks/movement/wallclimb_pure.h): the yaw fix every
# wc wish is built with, the "you leave the wall" test, the ground spot order and the fine ladder.
# Build + run: cmake --build build --config Release --target wallclimb_test && build\Release\wallclimb_test.exe
add_executable(wallclimb_test tests/wallclimb_test.cpp)

# Gate test for the whole-map pixel surf candidates (src/hacks/movement/ps_map.h): a brush wall face's
# top edge and its real ends, wedges/ramps refused, and the merge that turns a row of brushes
# back into one surf.
# Build + run: cmake --build build --config Release --target psmap_test && build\Release\psmap_test.exe
add_executable(psmap_test tests/psmap_test.cpp)

# Gate test for the crash log (src/hooks/crashlog.cpp) and the unique pattern scan
# (src/common.h): it really faults -- AV / divide by zero under __except -- and reads the record
# back. Writes to its own scratch file, never C:\botox-tf2\crash.log.
# Build + run: cmake --build build --config Release --target crashlog_test && build\Release\crashlog_test.exe
add_executable(crashlog_test tests/crashlog_test.cpp src/hooks/crashlog.cpp)
target_include_directories(crashlog_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${IMGUI_DIR} ${MH_DIR})
target_link_libraries(crashlog_test PRIVATE psapi)
target_compile_definitions(crashlog_test PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    CRASHLOG_DIR="${CMAKE_CURRENT_BINARY_DIR}/testout"
    CRASHLOG_FILE="${CMAKE_CURRENT_BINARY_DIR}/testout/crash_test.log"
    CRASHLOG_TEST_FILE="${CMAKE_CURRENT_BINARY_DIR}/testout/crash_test.log"
)
# /EHa: the test mixes C++ throw with __except on purpose (the throw must NOT be logged).
target_compile_options(crashlog_test PRIVATE /EHa)

# Gate test for the metaball envelope (src/hacks/hud/metaball.h): every slice sits on the iso
# surface, the neck pinches at d = 2*sqrt(2)*r and never bulges back, Pad covers the tips.
# NOTE the mitosis indicator no longer draws it -- the split pinches the glyphs themselves
# now (migoo.h). The header and this test stay because the shape is the only blob primitive here.
# Build + run: cmake --build build --config Release --target metaball_test && build\Release\metaball_test.exe
add_executable(metaball_test tests/metaball_test.cpp)

# Gate test for the mitosis warp (src/hacks/hud/miwarp.h): zero warp at both ends of the split,
# peak at the half-way pinch, area preserved, pivot on the outer edge so each label reaches
# across the join. The squash & stretch: text fallback AND inside the migoo.h picture.
# Build + run: cmake --build build --config Release --target miwarp_test && build\Release\miwarp_test.exe
add_executable(miwarp_test tests/miwarp_test.cpp)

# Gate test for ImGuiFreeTypeBuilderFlags_Stroke (font flag "outline" twin): real tahoma bake, the twin
# covers + grows past every glyph on all four sides with the base advance, AA / mono / bold monospace.
# Build + run: cmake --build build --config Release --target font_stroke_test && build\Release\font_stroke_test.exe
add_executable(font_stroke_test tests/font_stroke_test.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/freetype/imgui_freetype.cpp
)
target_include_directories(font_stroke_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${IMGUI_DIR} "${FREETYPE_STATIC_DIR}/include")
target_link_directories(font_stroke_test PRIVATE
    "${FREETYPE_STATIC_DIR}/lib" "$<$<CONFIG:Debug>:${FREETYPE_STATIC_DIR}/debug/lib>")
target_link_libraries(font_stroke_test PRIVATE optimized freetype debug freetyped user32 gdi32)
target_compile_definitions(font_stroke_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
set_target_properties(font_stroke_test PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Gate test for the mitosis split (src/hacks/hud/migoo.h): the chamfer distance transform against
# brute force, the furrow only ever thinning letters (never adding ink), the cut, the timeline,
# and mig::Render end to end on imgui's freetype atlas (tahoma bold) for both layouts, every
# frame written to build/testout/mitosis_*.ppm.
# Build + run: cmake --build build --config Release --target migoo_test && build\Release\migoo_test.exe
add_executable(migoo_test tests/migoo_test.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/freetype/imgui_freetype.cpp
)
target_include_directories(migoo_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${IMGUI_DIR} "${FREETYPE_STATIC_DIR}/include")
target_link_directories(migoo_test PRIVATE
    "${FREETYPE_STATIC_DIR}/lib" "$<$<CONFIG:Debug>:${FREETYPE_STATIC_DIR}/debug/lib>")
target_link_libraries(migoo_test PRIVATE optimized freetype debug freetyped user32 gdi32)
target_compile_definitions(migoo_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
set_target_properties(migoo_test PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Gate test for the build placement port (src/hacks/movement/buildplace.h): the SDK's ground sweep, fit
# and VerifyCorner rules against a box world, plus the box/segment tests the entity scan runs.
# Build + run: cmake --build build --config Release --target buildplace_test && build\Release\buildplace_test.exe
add_executable(buildplace_test tests/buildplace_test.cpp)

# Gate test for the bounding-sphere FOV reject (src/hacks/aim/aimbot/aim_fovreject.h), the cheap skip
# in front of PlayerBoneInFOV's bone rebuild. Brute-forces the one direction it may not be wrong
# in: a reject must mean no point of the sphere is inside the FOV cone.
# Build + run: cmake --build build --config Release --target aimfov_test && build\Release\aimfov_test.exe
add_executable(aimfov_test tests/aimfov_test.cpp)

# Gate test for the huntsman / sticky release grace (src/hacks/aim/aimbot/charge_release.h): hold
# aim key on mouse1 reads up on the cmd the shot fires; that cmd must still get aim.
# Build + run: cmake --build build --config Release --target chargerelease_test && build\Release\chargerelease_test.exe
add_executable(chargerelease_test tests/chargerelease_test.cpp)

# Gate test for the huntsman headshot zone (src/hacks/aim/aimbot/huntsman_zone.h): server ArrowTouch
# hitbox pick port; old bbox-top point = body shot from behind, zone point = head.
# Build + run: cmake --build build --config Release --target huntsman_zone_test && build\Release\huntsman_zone_test.exe
add_executable(huntsman_zone_test tests/huntsman_zone_test.cpp)

# Gate test for the Ambassador head crit range (src/hacks/aim/aimbot/ambassador.h): server never
# crits an Ambassador headshot past 1200u 2D, so hitscan aim must not prefer head there.
# Build + run: cmake --build build --config Release --target ambassador_test && build\Release\ambassador_test.exe
add_executable(ambassador_test tests/ambassador_test.cpp)

# Gate test for the aim signature scan (src/hacks/aim/sdk/sigscan.h): the memchr-anchored scan must
# return the same first match as the byte-by-byte loop it replaced, on every input.
# Build + run: cmake --build build --config Release --target sigscan_test && build\Release\sigscan_test.exe
# After a TF2 update also run: py tests\aim_sigcheck.py  (every aim sig vs the installed dlls)
add_executable(sigscan_test tests/sigscan_test.cpp)

# Gate test for the festivizer table (src/dependencies/data/skindata.h k_festiveDefs, generated by
# tools/gen_festivedefs.py): known yes/no defs, and k_wpnList's canFestivize flags vs the schema.
# Build + run: cmake --build build --config Release --target festive_test && build\Release\festive_test.exe
add_executable(festive_test tests/festive_test.cpp)

# Gate test for the menu's layout math (src/hacks/menu/menu_flow.h): the group box notch over its
# own border, the accent rule at a narrow width, the right-aligned header tab strip, and the
# section height round trip the two-column flow runs every frame.
# Build + run: cmake --build build --config Release --target menuflow_test && build\Release\menuflow_test.exe
add_executable(menuflow_test tests/menuflow_test.cpp)

# Gate test for the menu's group box flow (src/hacks/menu/menu_chrome.h) against a real ImGui
# context -- no window, no device: balanced push/pop, heights that converge, boxes that do not
# overlap or leave the panel, and a culled box that keeps its size. Links botox's own ImGui.
# Build + run: cmake --build build --config Release --target menuchrome_test && build\Release\menuchrome_test.exe
add_executable(menuchrome_test tests/menuchrome_test.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/freetype/imgui_freetype.cpp
)
target_include_directories(menuchrome_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${IMGUI_DIR} "${FREETYPE_STATIC_DIR}/include")
target_link_directories(menuchrome_test PRIVATE
    "${FREETYPE_STATIC_DIR}/lib" "$<$<CONFIG:Debug>:${FREETYPE_STATIC_DIR}/debug/lib>")
target_link_libraries(menuchrome_test PRIVATE optimized freetype debug freetyped user32 gdi32)
target_compile_definitions(menuchrome_test PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
# Asserts ON in release too: a push/pop leak in the flow is an IM_ASSERT, and the point of
# this target is to hit it.
target_compile_options(menuchrome_test PRIVATE $<$<CONFIG:Release>:/UNDEBUG>)
set_target_properties(menuchrome_test PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Gate test for the movement > points look (src/hacks/movement/points_style.h): ring gap masks,
# shapes, designs, style table. Real ImGui draw list, no device.
# Build + run: cmake --build build --config Release --target points_style_test && build\Release\points_style_test.exe
add_executable(points_style_test tests/points_style_test.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/freetype/imgui_freetype.cpp
)
target_include_directories(points_style_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${IMGUI_DIR} "${FREETYPE_STATIC_DIR}/include")
target_link_directories(points_style_test PRIVATE
    "${FREETYPE_STATIC_DIR}/lib" "$<$<CONFIG:Debug>:${FREETYPE_STATIC_DIR}/debug/lib>")
target_link_libraries(points_style_test PRIVATE optimized freetype debug freetyped user32 gdi32)
target_compile_definitions(points_style_test PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
set_target_properties(points_style_test PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Gate test for the settings tab "visuals config" key list (src/hacks/menu/visual_keys.h):
# sorted + unique (binary search), visual keys in, settings/movement/aim/skin keys out.
# Regenerate the list: python tools/gen_visual_keys.py --write
# Build + run: cmake --build build --config Release --target visualkeys_test && build\Release\visualkeys_test.exe
add_executable(visualkeys_test tests/visualkeys_test.cpp)

# Gate test for visuals > images list text form (src/hacks/hud/screen_image_pure.h, same file in
# botox csgo + css): round trip exact, commas in paths, bad lines dropped alone, fits the cfg line.
# Build + run: cmake --build build --config Release --target screen_image_test && build\Release\screen_image_test.exe
add_executable(screen_image_test tests/screen_image_test.cpp)

# Gate test for the MV_DetectWallLines broadphase box (src/hacks/movement/mv_scanbound.h): the one
# trace that replaces sixteen. Re-runs the scan loop's own per-direction arithmetic and asserts
# the box contains every trace it would have run -- safe AND tight.
# Build + run: cmake --build build --config Release --target mvscan_test && build\Release\mvscan_test.exe
add_executable(mvscan_test tests/mvscan_test.cpp)

# Gate test for the edgebug marker's z (src/hacks/movement/rc_edge.h): the walk out to the nearest lip
# of the floor a marker sits on, so a slanted brush reports the height you slide off at instead
# of the height you clicked. Flat / slanted / stepped / walled floors, no engine.
# Build + run: cmake --build build --config Release --target rcedge_test && build\Release\rcedge_test.exe
add_executable(rcedge_test tests/rcedge_test.cpp)

# Gate test for the net settings decision rule (src/hacks/network/netcvar.h) and the movement
# pipeline's wall-clock budget (src/hacks/movement/cmdbudget.h). Covers the two defects behind
# "packet loss + net settings do nothing": the FCVAR_NOT_CONNECTED tier table (a missing
# cl_lagcompensation burned the pump's retries and abandoned the whole preset), TF2's own
# IsConnectedUserInfoChangeAllowed rule, the rate trio opt-in, and that a per-FRAME budget
# sized off a TICK cannot exceed its share of wall clock.
# Build + run: cmake --build build --config Release --target netcvar_test && build\Release\netcvar_test.exe
add_executable(netcvar_test tests/netcvar_test.cpp)

# Gate test for the receive-buffer bump (src/hacks/network/netbuf_pure.h): main-thread stalls
# overflowed the udp socket's 64 KB receive buffer and read as net_graph loss. Covers the
# grow/leave-alone rule and the lock-free seen-list the recvfrom hot path scans.
# Build + run: cmake --build build --config Release --target netbuf_test && build\Release\netbuf_test.exe
add_executable(netbuf_test tests/netbuf_test.cpp)

# Gate test for multihud's engine-free half (src/hacks/hud/multihud_pure.h): hud folder detection
# (one level of zip nesting), the search path plan (tf/custom huds out while a pick is live, ours
# re-added last = on top, restore order), the dirs a switch reloads, scheme second spelling,
# material names.
# Build + run: cmake --build build --config Release --target multihud_test && build\Release\multihud_test.exe
add_executable(multihud_test tests/multihud_test.cpp)

# Gate test for the no spread playerperf request (src/hacks/aim/aimbot/playerperf_pure.h): a bare
# "playerperf" dumped the whole 60-record history ~10x a second = ~30 KB/s of reliable incoming
# data = incoming choke + packet loss with the aim half loaded (11-10). Asks for one record now.
# Build + run: cmake --build build --config Release --target playerperf_test && build\Release\playerperf_test.exe
add_executable(playerperf_test tests/playerperf_test.cpp)

# Gate test for the csgo team counter layout (src/hacks/hud/teamcounter_layout.h, drawn by
# src/hacks/aim/visuals/teamcounter.cpp): comp / casual pick, avatar boxes vs the panorama css, health bar,
# timer text, borders, skulls.
# Build + run: cmake --build build --config Release --target teamcounter_test && build\Release\teamcounter_test.exe
add_executable(teamcounter_test tests/teamcounter_test.cpp)

# Gate test for web on surface's engine-free math (src/hacks/web/websurf_math.h): quad basis,
# crosshair hit -> page uv, rounded outline, aspect presets, address bar -> url, matrix transpose.
# Build + run: cmake --build build --config Release --target websurf_test && build\Release\websurf_test.exe
add_executable(websurf_test tests/websurf_test.cpp)

# Gate test for the killstreak carry-over across demos (src/hacks/hud/demostreak.h): demo load
# events keep the streak, a rewind does not count the replayed kills twice, a death still ends it,
# live play unchanged. Same file as fpsoverlay's.
# Build + run: cmake --build build --config Release --target demostreak_test && build\Release\demostreak_test.exe
add_executable(demostreak_test tests/demostreak_test.cpp)

# Gate test for the movement recorder's serialization (src/hacks/movement/recorder_ser.h): round
# trip + corrupt/truncated-buffer refusal.
# Build + run: cmake --build build --config Release --target recorder_test && build\Release\recorder_test.exe
add_executable(recorder_test tests/recorder_test.cpp)

# Gate test for the detection core (src/hacks/movement/detections_core.h): physical edgebug + fresh gate.
# Build + run: cmake --build build --config Release --target detections_test && build\Release\detections_test.exe
add_executable(detections_test tests/detections_test.cpp)
# Gate test for the edge surf core (src/hacks/movement/edgesurf_core.h): the TF2 engine knobs (wb0 pin tolerance, no air duck crop).
# Build + run: cmake --build build --config Release --target esurf_test && build\Release\esurf_test.exe
add_executable(esurf_test tests/esurf_test.cpp)
# Gate test for ramp slide (src/hacks/movement/edgesurf_ramp.h): the edge surf core on a sheared world, model engine.
# Build + run: cmake --build build --config Release --target esurf_ramp_test && build\Release\esurf_ramp_test.exe
add_executable(esurf_ramp_test tests/esurf_ramp_test.cpp)
# Gate test for walk off entry (src/hacks/movement/edgesurf_walkoff.h): step off a ledge into an edge surf ride, model engine.
# Build + run: cmake --build build --config Release --target esurf_walkoff_test && build\Release\esurf_walkoff_test.exe
add_executable(esurf_walkoff_test tests/esurf_walkoff_test.cpp)
# Gate test for edge surf act W (src/hacks/movement/edgesurf_core.h): your keys flown on guide ticks while the plan holds, model engine.
# Build + run: cmake --build build --config Release --target esurf_keys_test && build\Release\esurf_keys_test.exe
add_executable(esurf_keys_test tests/esurf_keys_test.cpp)
# Gate test for the steer key's outside corner on an edge surf ride (src/hacks/movement/edgesurf_corner.h), model engine.
# Build + run: cmake --build build --config Release --target esurf_corner_test && build\Release\esurf_corner_test.exe
add_executable(esurf_corner_test tests/esurf_corner_test.cpp)
# Gate test for the jumpstats core (src/hacks/movement/jumpstats_core.h): botox jump_stats types/gates.
# Build + run: cmake --build build --config Release --target jumpstats_test && build\Release\jumpstats_test.exe
add_executable(jumpstats_test tests/jumpstats_test.cpp)
# Gate test for the jump units core (src/hacks/movement/units_core.h): every landing updates.
# Build + run: cmake --build build --config Release --target units_test && build\Release\units_test.exe
add_executable(units_test tests/units_test.cpp)
# Gate test for ESP's ESP pure math (src/hacks/esp/esp_math.h): oof-arrow edge placement
# + distance fade. No SDK deps, so no AIM_DIR flags needed.
# Build + run: cmake --build build --config Release --target esp_math_test && build\Release\esp_math_test.exe
add_executable(esp_math_test tests/esp_math_test.cpp)
# Gate test for esp label declutter (src/hacks/esp/esp_declutter.h): stacks shoved apart, nearest holds.
# Build + run: cmake --build build --config Release --target esp_declutter_test && build\Release\esp_declutter_test.exe
add_executable(esp_declutter_test tests/esp_declutter_test.cpp)
# Gate test for World fx's aspect ratio letterbox/pillarbox math (src/hacks/visuals/world_fx.h).
# Build + run: cmake --build build --config Release && build\Release\worldfx_test.exe
add_executable(worldfx_test tests/worldfx_test.cpp)

# Gate test for Sky/clouds' sky/clouds pure math (src/hacks/visuals/mc_world_math.h): AngleVectors
# orthonormality, the corner-ray linearity the fixed-function quad draw depends on, and the
# cloud-offset wrap/drift rate.
# Build + run: cmake --build build --config Release --target mcworld_test && build\Release\mcworld_test.exe
add_executable(mcworld_test tests/mcworld_test.cpp)
# Gate test for World fx 2's pure helpers (src/hacks/visuals/world_fx2.h).
# Build + run: cmake --build build --config Release --target worldfx2_test && build\Release\worldfx2_test.exe
add_executable(worldfx2_test tests/worldfx2_test.cpp)
# Gate test for world's pure helpers (src/hacks/visuals/world_fx3_math.h): world hit marker
# impact pick + fade, trail stepping, rainbow, ragdoll force modes, sun drift, hud panel names.
add_executable(worldfx3_test tests/worldfx3_test.cpp)
# Gate test for the fonts tab's pure helpers (src/hacks/menu/fonts.h): settings signature, the
# 250ms settle gate, freetype-flags -> vgui face mapping, indicator px.
# Build + run: cmake --build build --config Release --target fonts_test && build\Release\fonts_test.exe
add_executable(fonts_test tests/fonts_test.cpp)

# Gate test for the botox chams layer list (src/hacks/visuals/chams_layers.h): config parse/format
# round trip, garbage skip, dropdown toggle order.
# Build + run: cmake --build build --config Release --target chams_layers_test && build\Release\chams_layers_test.exe
add_executable(chams_layers_test tests/chams_layers_test.cpp)

# Gate test for the chams vs tables (fx_cham_build.sh output): rigid row reads no bone streams, skinned row
# reads both, tangent only in two tone layout 1, all vs_3_0, every ps mode present.
# Build + run: cmake --build build --config Release --target chamvs_test && build\Release\chamvs_test.exe
add_executable(chamvs_test tests/chamvs_test.cpp)

# Gate test for the spectator list's pure helpers (src/hacks/hud/spec_pure.h): utf8 cut, imgur link
# resolve, url cache hash, eyes row layout.
# Build + run: cmake --build build --config Release --target specpure_test && build\Release\specpure_test.exe
add_executable(specpure_test tests/specpure_test.cpp)

# Gate test for the hat changer (src/hacks/visuals/hats_pure.h) against the generated cosmetic table
# (src/dependencies/data/hatdata.h, tools/gen_hatdata.py): model decode, bodygroup math, known items.
# Build + run: cmake --build build --config Release --target hats_test && build\Release\hats_test.exe
add_executable(hats_test tests/hats_test.cpp)

# Gate test for the skinchanger's edit classifier (src/hacks/visuals/skins_pure.h): which edits
# fire a cl_fullupdate at once, which wait for typing to settle, which show live with none.
# Build + run: cmake --build build --config Release --target skins_test && build\Release\skins_test.exe
add_executable(skins_test tests/skins_test.cpp)

# Gate test for peer-to-peer skin sharing's wire format (src/hacks/visuals/skinshare_pure.h):
# round trip, probe vs loadout, header fields, hostile input clamped / dropped.
# Build + run: cmake --build build --config Release --target skinshare_test && build\Release\skinshare_test.exe
add_executable(skinshare_test tests/skinshare_test.cpp)

# Gate test for the csgo weapon selection (src/hacks/aim/visuals/weaponsel.cpp): the generated def table
# (src/hacks/hud/weaponsel_table.h, tools/gen_weaponsel.py) and every botox-assets weaponsel/*.svg
# through the DLL's nanosvg: parses, rasterises, fills its box.
# Build + run: cmake --build build --config Release --target weaponsel_test && build\Release\weaponsel_test.exe
add_executable(weaponsel_test tests/weaponsel_test.cpp)

# Gate test for ConVar string writes (src/globals/cvarstr.h): the game must be able to free the block.
# Build + run: cmake --build build --config Release --target cvarstr_test && build\Release\cvarstr_test.exe
add_executable(cvarstr_test tests/cvarstr_test.cpp)

endif() # EXISTS tests
