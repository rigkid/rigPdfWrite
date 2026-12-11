file(READ "${CMAKE_CURRENT_LIST_DIR}/pack.json" PACK_JSON)
string(JSON PACK_NAME GET "${PACK_JSON}" name)

include(FetchContent)

# Print export does not need PDF 2.0 encryption; skip OpenSSL on Pi/desktop.
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(PDFHUMMUS_NO_OPENSSL TRUE CACHE BOOL "rigPdfWrite: no OpenSSL" FORCE)

FetchContent_Declare(
	PDFHummus
	GIT_REPOSITORY https://github.com/galkahana/PDF-Writer.git
	GIT_TAG v4.9.0
	GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(PDFHummus)

if(NOT TARGET rigComponent)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigComponent")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigComponent")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigComponent")
	endif()
endif()

if(NOT TARGET rigProject)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigProject")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigProject")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigProject")
	endif()
endif()

if(NOT TARGET rigColorspace)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigColorspace")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigColorspace")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigColorspace")
	endif()
endif()

if(NOT TARGET rigImage)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigImage")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigImage")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigImage")
	endif()
endif()

if(NOT TARGET rigLayoutComponent)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigLayoutComponent")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigLayoutComponent")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigLayoutComponent")
	endif()
endif()

include("${RIGKIT_ROOT}/cmake/ImVarFontCore.cmake")
set(_rigPdfWrite_has_varfont FALSE)
if(TARGET imvarfont_core)
	set(_rigPdfWrite_has_varfont TRUE)
else()
	message(STATUS "rigPdfWrite: imvarfont_core unavailable - CText falls back to WriteText")
endif()

set(_rigPdfWrite_sources
	src/rigPdfWrite.cpp
	src/rigPdfWrite.h
	src/PdfEmit.cpp
	src/PdfEmit.h
	src/PdfEmitInternal.h
	src/PdfEmitPreflight.cpp
	src/PdfEmitPrimitives.cpp
	src/PdfEmitText.cpp
	src/PdfEmitMarks.cpp
)
if(_rigPdfWrite_has_varfont)
	list(APPEND _rigPdfWrite_sources
		src/PdfShape.cpp
		src/PdfShape.h
	)
endif()

add_library(${PACK_NAME} STATIC ${_rigPdfWrite_sources})
target_link_libraries(${PACK_NAME} PUBLIC rigkit)
if(TARGET rigComponent)
	target_link_libraries(${PACK_NAME} PUBLIC rigComponent)
endif()
if(TARGET rigProject)
	target_link_libraries(${PACK_NAME} PUBLIC rigProject)
endif()
if(TARGET rigColorspace)
	target_link_libraries(${PACK_NAME} PUBLIC rigColorspace)
endif()
if(TARGET rigImage)
	target_link_libraries(${PACK_NAME} PUBLIC rigImage)
endif()
if(TARGET rigLayoutComponent)
	target_link_libraries(${PACK_NAME} PUBLIC rigLayoutComponent)
endif()
# Shared spread paint list / footprint walk (LayoutOps) — same walker as the reader.
if(NOT TARGET rigLayout)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_dep "${RIGKIT_ROOT}/packs/rigLayout")
	else()
		set(_dep "${CMAKE_SOURCE_DIR}/packs/rigLayout")
	endif()
	if(EXISTS "${_dep}/CMakeLists.txt")
		add_subdirectory("${_dep}" "${CMAKE_BINARY_DIR}/packs/rigLayout")
	endif()
endif()
if(TARGET rigLayout)
	target_link_libraries(${PACK_NAME} PUBLIC rigLayout)
endif()
if(TARGET PDFHummus::PDFWriter)
	target_link_libraries(${PACK_NAME} PRIVATE PDFHummus::PDFWriter)
elseif(TARGET PDFWriter)
	target_link_libraries(${PACK_NAME} PRIVATE PDFWriter)
else()
	message(FATAL_ERROR "rigPdfWrite: PDF-Writer target not found after FetchContent")
endif()
target_include_directories(${PACK_NAME} PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>
)
target_compile_definitions(${PACK_NAME} PUBLIC RIGKIT_HAS_RIGPDFWRITE=1)

if(_rigPdfWrite_has_varfont)
	set(_rigComponent_src "${CMAKE_CURRENT_LIST_DIR}/../rigComponent/src")
	if(EXISTS "${_rigComponent_src}/CText.h")
		target_include_directories(${PACK_NAME} PRIVATE "${_rigComponent_src}")
	endif()
	target_link_libraries(${PACK_NAME} PRIVATE imvarfont_core)
	if(TARGET imvarfont_gl_stub AND NOT IMVARFONT_HOST_GL)
		target_link_libraries(${PACK_NAME} PRIVATE imvarfont_gl_stub)
	endif()
	# FreeType headers for glyph outline decompose. Re-state PDF-Writer's FreeType
	# after imvarfont_core so static archives still resolve FT_Set_Var_* (MM).
	find_package(Freetype QUIET)
	if(Freetype_FOUND)
		get_target_property(_ft_inc Freetype::Freetype INTERFACE_INCLUDE_DIRECTORIES)
		if(_ft_inc)
			target_include_directories(${PACK_NAME} PRIVATE ${_ft_inc})
		endif()
	endif()
	if(TARGET FreeType)
		target_link_libraries(${PACK_NAME} PRIVATE FreeType)
	elseif(TARGET PDFHummus::FreeType)
		target_link_libraries(${PACK_NAME} PRIVATE PDFHummus::FreeType)
	endif()
	message(STATUS "rigPdfWrite: shaped CText via imvarfont_core")
endif()

message(STATUS "Configured pack: ${PACK_NAME} (PDF emit via PDF-Writer)")
