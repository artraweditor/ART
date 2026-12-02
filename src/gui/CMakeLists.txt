# Common source files for both CLI and non-CLI execautables
set(CLISOURCEFILES
    alignedmalloc.cc
    edit.cc
    main-cli.cc
    options.cc
    paramsedited.cc
    exiffiltersettings.cc
    makeicc.cc
    bootstrap.cc
    )

set(NONCLISOURCEFILES
    adjuster.cc
    alignedmalloc.cc
    batchqueue.cc
    batchqueuebuttonset.cc
    batchqueueentry.cc
    batchqueuepanel.cc
    bayerpreprocess.cc
    bayerprocess.cc
    bayerrawexposure.cc
    blackwhite.cc
    bqentryupdater.cc
    browserfilter.cc
    cacheimagedata.cc
    cachemanager.cc
    cacorrection.cc
    checkbox.cc
    chmixer.cc
    clipboard.cc
    coarsepanel.cc
    coloredbar.cc
    coordinateadjuster.cc
    crop.cc
    crophandler.cc
    cropwindow.cc
    cursormanager.cc
    curveeditor.cc
    curveeditorgroup.cc
    darkframe.cc
    defringe.cc
    diagonalcurveeditorsubgroup.cc
    dirbrowser.cc
    denoise.cc
    distortion.cc
    dynamicprofilepanel.cc
    edit.cc
    editorpanel.cc
    editwindow.cc
    textureboost.cc
    exiffiltersettings.cc
    exifpanel.cc
    extprog.cc
    filebrowser.cc
    filebrowserentry.cc
    filecatalog.cc
    filepanel.cc
    filethumbnailbuttonset.cc
    filmsimulation.cc
    filterpanel.cc
    flatcurveeditorsubgroup.cc
    flatfield.cc
    gradient.cc
    guiutils.cc
    histogrampanel.cc
    history.cc
    icmpanel.cc
    ilabel.cc
    imagearea.cc
    imageareapanel.cc
    impulsedenoise.cc
    indclippedpanel.cc
    inspector.cc
    iptcpanel.cc
    labcurve.cc
    lensgeom.cc
    lensprofile.cc
    lockablecolorpicker.cc
    lwbutton.cc
    lwbuttonset.cc
    main.cc
    mycurve.cc
    mydiagonalcurve.cc
    myflatcurve.cc
    navigator.cc
    options.cc
    paramsedited.cc
    partialpastedlg.cc
    pcvignette.cc
    perspective.cc
    placesbrowser.cc
    popupbutton.cc
    popupcommon.cc
    popuptogglebutton.cc
    preferences.cc
    preprocess.cc
    previewhandler.cc
    previewloader.cc
    previewmodepanel.cc
    previewwindow.cc
    profilepanel.cc
    profilestorecombobox.cc
    prsharpening.cc
    rawcacorrection.cc
    rawexposure.cc
    recentbrowser.cc
    resize.cc
    rgbcurves.cc
    rotate.cc
    rtimage.cc
    rtsurface.cc
    rtscalable.cc
    rtwindow.cc
    saveasdlg.cc
    saveformatpanel.cc
    sensorbayer.cc
    sensorxtrans.cc
    toneequalizer.cc
    sharpening.cc
    shcselector.cc
    soundman.cc
    splash.cc
    spot.cc
    thresholdadjuster.cc
    thresholdselector.cc
    thumbbrowserbase.cc
    thumbbrowserentrybase.cc
    thumbimageupdater.cc
    thumbnail.cc
    tonecurve.cc
    toolbar.cc
    toolpanel.cc
    toolpanelcoord.cc
    dirtreeview.cc
    vignetting.cc
    whitebalance.cc
    xtransprocess.cc
    xtransrawexposure.cc
    zoompanel.cc
    drcompression.cc
    localcontrast.cc
    metadatapanel.cc
    colorwheel.cc
    softlight.cc
    dehaze.cc
    logencoding.cc
    areamask.cc
    maskspanel.cc
    grain.cc
    smoothing.cc
    colorcorrection.cc
    exposure.cc
    saturation.cc
    hslequalizer.cc
    filmnegative.cc
    dateentry.cc
    wbpresets.cc
    wbprovider.cc
    controllines.cc
    filecatalog_rename.cc
    focusmask.cc
    shortcutsmanager.cc
    shortcutseditor.cc
    shortcuttable.cc
    systemshortcuts.cc
    shortcutdefs.cc
    session.cc
    remotecmd.cc
    thumbimgcache.cc
    clutparamspanel.cc
    gdkcolormgmt.cc
    previewimage.cc
    )

include_directories(BEFORE "${CMAKE_CURRENT_BINARY_DIR}")

if(APPLE AND ART_BUILD_GUI)
    pkg_check_modules(MacIntegration gtk-mac-integration-gtk3)
    if(NOT MacIntegration_FOUND)
        find_package(MacIntegration REQUIRED)
    else()
        set(EXTRA_LIBDIR ${EXTRA_LIBDIR} ${MacIntegration_LIBDIR})
    endif()
    set(EXTRA_LIB_RTGUI ${MacIntegration_LIBRARIES})
    set(EXTRA_INCDIR ${EXTRA_INCDIR} ${MacIntegration_INCLUDE_DIRS})
endif()

if(WIN32)
    if (ART_USES_UCRT)
        message(STATUS "ucrt detected, setting locale to UTF8")
        set(EXTRA_SRC_CLI myicon.rc utf8.rc)
        set(EXTRA_SRC_NONCLI myicon.rc utf8.rc)
    else()
        set(EXTRA_SRC_CLI myicon.rc)
        set(EXTRA_SRC_NONCLI myicon.rc)
    endif()
    set(EXTRA_LIB_RTGUI winmm)
    include_directories(${EXTRA_INCDIR}
        ${CAIROMM_INCLUDE_DIRS}
        ${GIOMM_INCLUDE_DIRS}
        ${GIO_INCLUDE_DIRS}
        ${GLIB2_INCLUDE_DIRS}
        ${GLIBMM_INCLUDE_DIRS}
        ${GTKMM_INCLUDE_DIRS}
        ${GTK_INCLUDE_DIRS}
        ${LENSFUN_INCLUDE_DIRS}
        ${RSVG_INCLUDE_DIRS}
        ${EXIV2_INCLUDE_DIRS}
        )
    link_directories(.
        ${EXTRA_LIBDIR}
        ${CAIROMM_LIBRARY_DIRS}
        ${GIOMM_LIBRARY_DIRS}
        ${GIO_LIBRARY_DIRS}
        ${GLIB2_LIBRARY_DIRS}
        ${GLIBMM_LIBRARY_DIRS}
        ${GTKMM_LIBRARY_DIRS}
        ${GTK_LIBRARY_DIRS}
        ${LENSFUN_LIBRARY_DIRS}
        ${RSVG_LIBRARY_DIRS}
        )
else()
    include_directories(${EXTRA_INCDIR}
        ${CANBERRA-GTK_INCLUDE_DIRS}
        ${EXPAT_INCLUDE_DIRS}
        ${FFTW3F_LIBRARY_DIRS}
        ${CAIROMM_INCLUDE_DIRS}
        ${GIOMM_INCLUDE_DIRS}
        ${GIO_INCLUDE_DIRS}
        ${GLIB2_INCLUDE_DIRS}
        ${GLIBMM_INCLUDE_DIRS}
        ${GOBJECT_INCLUDE_DIRS}
        ${GTHREAD_INCLUDE_DIRS}
        ${GTKMM_INCLUDE_DIRS}
        ${GTK_INCLUDE_DIRS}
        ${LCMS_INCLUDE_DIRS}
        ${LENSFUN_INCLUDE_DIRS}
        ${RSVG_INCLUDE_DIRS}
        ${EXIV2_INCLUDE_DIRS}
        )
    link_directories(${EXTRA_LIBDIR}
        ${CANBERRA-GTK_LIBRARY_DIRS}
        ${EXPAT_LIBRARY_DIRS}
        ${FFTW3F_LIBRARY_DIRS}
        ${CAIROMM_LIBRARY_DIRS}
        ${GIOMM_LIBRARY_DIRS}
        ${GIO_LIBRARY_DIRS}
        ${GLIB2_LIBRARY_DIRS}
        ${GLIBMM_LIBRARY_DIRS}
        ${GOBJECT_LIBRARY_DIRS}
        ${GTHREAD_LIBRARY_DIRS}
        ${GTKMM_LIBRARY_DIRS}
        ${GTK_LIBRARY_DIRS}
        ${LCMS_LIBRARY_DIRS}
        ${LENSFUN_LIBRARY_DIRS}
        ${RSVG_LIBRARY_DIRS}
        )
endif()

# Excluding libatomic needed by Clang/FreeBSD, #3636
if(OPENMP_FOUND AND "${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
    set(EXTRA_LIB_RTGUI ${EXTRA_LIB_RTGUI} "atomic")
endif()

if(LIBRAW_FOUND)
    link_directories(${LIBRAW_LIBRARY_DIRS})
endif()
if(OCIO_FOUND)
    include_directories(${OCIO_INCLUDE_DIRS})
    link_directories(${OCIO_LIBRARY_DIRS})
endif()
if(CTL_FOUND)
    include_directories(${CTL_INCLUDE_DIRS})
endif()

if(SIMDE_INCLUDE_DIRS)
    include_directories("${SIMDE_INCLUDE_DIRS}")
endif()

# macOS: do not let gtkmm & co. load another GTK than the one that is linked
# (cmake/modules/ARTRetargetGtk.cmake); the link directories must be final
if(APPLE AND ART_BUILD_GUI)
    include(ARTRetargetGtk)
    art_retarget_gtk()
endif()

# Create new executables targets. Each one is optional (ART_BUILD_GUI,
# ART_BUILD_CLI): what is not built does not need its dependencies
if(ART_BUILD_GUI)
    add_executable(art ${EXTRA_SRC_NONCLI} ${NONCLISOURCEFILES}
        dialogs/macwindow.cc)
    # zenity-like dialogs for user commands; deliberately independent of
    # art_engine
    add_executable(art-dialogs ${EXTRA_SRC_NONCLI}
        dialogs/main.cc
        dialogs/dialogs.cc
        dialogs/macwindow.cc
        dialogs/theme.cc)
endif()
if(ART_BUILD_CLI)
    add_executable(art-cli ${EXTRA_SRC_CLI} ${CLISOURCEFILES})
endif()

if(TARGET art_gtk_retarget)
    foreach(_t art art-dialogs art-cli)
        if(TARGET ${_t})
            add_dependencies(${_t} art_gtk_retarget)
        endif()
    endforeach()
endif()

# What the command line program is made of, also used by libART (src/libart),
# which embeds it: it exists even when ART-cli itself is not built
set(ART_CLI_SOURCES ${EXTRA_SRC_CLI} ${CLISOURCEFILES} PARENT_SCOPE)
set(ART_CLI_LIBRARIES
    art_engine
    art_utils
    ${EXPAT_LIBRARIES}
    ${EXTRA_LIB_RTGUI}
    ${FFTW3F_LIBRARIES}
    ${GIOMM_LIBRARIES}
    ${GIO_LIBRARIES}
    ${GLIB2_LIBRARIES}
    ${GLIBMM_LIBRARIES}
    ${GOBJECT_LIBRARIES}
    ${GTHREAD_LIBRARIES}
    ${JPEG_LIBRARIES}
    ${LCMS_LIBRARIES}
    ${PNG_LIBRARIES}
    ${TIFF_LIBRARIES}
    ${ZLIB_LIBRARIES}
    ${LENSFUN_LIBRARIES}
    ${RSVG_LIBRARIES}
    ${EXIV2_LIBRARIES}
    )
if(HAS_MIMALLOC)
    list(APPEND ART_CLI_LIBRARIES mimalloc)
endif()
if(APPLE)
    list(APPEND ART_CLI_LIBRARIES "-framework Foundation")
endif()
set(ART_CLI_LIBRARIES ${ART_CLI_LIBRARIES} PARENT_SCOPE)

# Add dependencies to executables targets
if(ART_BUILD_GUI)
    add_dependencies(art UpdateInfo)
    add_dependencies(art-dialogs UpdateInfo)
    target_compile_definitions(art PUBLIC GUIVERSION)
endif()
if(ART_BUILD_CLI)
    add_dependencies(art-cli UpdateInfo)
    target_compile_definitions(art-cli PUBLIC CLIVERSION)
endif()

# Set executables targets properties, i.e. output filename and compile flags
# for "Debug" builds, open a console in all cases for Windows version
if(ART_BUILD_GUI)
    if((WIN32) AND NOT(UPPER_CMAKE_BUILD_TYPE STREQUAL "DEBUG"))
        set_target_properties(art PROPERTIES LINK_FLAGS "-mwindows")
        set_target_properties(art-dialogs PROPERTIES LINK_FLAGS "-mwindows")
    endif()
    set_target_properties(art PROPERTIES COMPILE_FLAGS "${CMAKE_CXX_FLAGS}" OUTPUT_NAME ART)
    set_target_properties(art-dialogs PROPERTIES COMPILE_FLAGS "${CMAKE_CXX_FLAGS}" OUTPUT_NAME ART-dialogs)
endif()
if(ART_BUILD_CLI)
    set_target_properties(art-cli PROPERTIES COMPILE_FLAGS "${CMAKE_CXX_FLAGS}" OUTPUT_NAME ART-cli)
endif()

# Add linked libraries dependencies to executables targets
if(ART_BUILD_GUI)
    target_link_libraries(art PUBLIC
        art_engine
        art_utils
        ${CANBERRA-GTK_LIBRARIES}
        ${CAIROMM_LIBRARIES}
        ${EXPAT_LIBRARIES}
        ${EXTRA_LIB_RTGUI}
        ${FFTW3F_LIBRARIES}
        ${GIOMM_LIBRARIES}
        ${GIO_LIBRARIES}
        ${GLIB2_LIBRARIES}
        ${GLIBMM_LIBRARIES}
        ${GOBJECT_LIBRARIES}
        ${GTHREAD_LIBRARIES}
        ${GTKMM_LIBRARIES}
        ${GTK_LIBRARIES}
        ${JPEG_LIBRARIES}
        ${LCMS_LIBRARIES}
        ${PNG_LIBRARIES}
        ${TIFF_LIBRARIES}
        ${ZLIB_LIBRARIES}
        ${LENSFUN_LIBRARIES}
        ${RSVG_LIBRARIES}
        ${EXIV2_LIBRARIES}
        )

    target_link_libraries(art-dialogs PUBLIC
        art_utils
        ${GIOMM_LIBRARIES}
        ${GIO_LIBRARIES}
        ${GLIB2_LIBRARIES}
        ${GLIBMM_LIBRARIES}
        ${GOBJECT_LIBRARIES}
        ${GTHREAD_LIBRARIES}
        ${GTKMM_LIBRARIES}
        ${GTK_LIBRARIES}
        )

    if(HAS_MIMALLOC)
        target_link_libraries(art PUBLIC mimalloc)
    endif()

    if(APPLE)
        target_link_libraries(art PRIVATE "-framework ApplicationServices -framework Carbon -framework Foundation -framework AppKit")
        target_link_libraries(art-dialogs PRIVATE "-framework Foundation -framework AppKit")
        set_source_files_properties(dialogs/macwindow.cc PROPERTIES COMPILE_FLAGS "-x objective-c++")
    endif()
endif()

if(ART_BUILD_CLI)
    target_link_libraries(art-cli PUBLIC ${ART_CLI_LIBRARIES})
endif()

# Unit tests of the shortcut table (pure logic: needs GDK's keyval helpers but
# no display); run with `ctest -R shortcuts`
if(ART_BUILD_GUI)
    add_executable(art-shortcuts-test EXCLUDE_FROM_ALL
        test_shortcuts.cc
        shortcuttable.cc
        systemshortcuts.cc
        shortcutdefs.cc
        ../engine/cJSON.c)
    target_link_libraries(art-shortcuts-test PRIVATE art_utils ${GTK_LIBRARIES} ${GLIB2_LIBRARIES} ${GLIBMM_LIBRARIES})
    if(APPLE)
        target_link_libraries(art-shortcuts-test PRIVATE "-framework Carbon -framework Foundation")
    endif()
    target_compile_definitions(art-shortcuts-test PRIVATE
        ART_LANGUAGES_DIR="${PROJECT_SOURCE_DIR}/data/languages"
        ART_DATA_DIR="${PROJECT_SOURCE_DIR}/data")
    add_test(NAME shortcuts COMMAND art-shortcuts-test)
endif()

# Unit tests of the headless history/snapshot model (header-only, no engine, no
# GTK); run with `ctest -R history-model`
add_executable(art-history-model-test EXCLUDE_FROM_ALL
    ../engine/remote/test_history_model.cc)
add_test(NAME history-model COMMAND art-history-model-test)

# Unit tests of the Unix socket transport and the wire protocol of the server
# mode (no engine, no GTK); run with `ctest -R ipc`
add_executable(art-ipc-test EXCLUDE_FROM_ALL
    ../engine/remote/test_ipc.cc
    ../engine/remote/unix_socket.cc
    ../engine/remote/wire.cc)
find_package(Threads REQUIRED)
target_link_libraries(art-ipc-test PRIVATE Threads::Threads)
add_test(NAME ipc COMMAND art-ipc-test)

# Install executables
if(ART_BUILD_GUI)
    install(TARGETS art DESTINATION ${BINDIR})
    install(TARGETS art-dialogs DESTINATION ${BINDIR})
endif()
if(ART_BUILD_CLI)
    install(TARGETS art-cli DESTINATION ${BINDIR})
endif()
