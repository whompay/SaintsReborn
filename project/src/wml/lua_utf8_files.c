/* UTF-8 file names for Lua (see lua_utf8_files.h). The header is also
 * included first here (CMakeLists.txt); below, the names are the C runtime's
 * own functions again. */
#include "lua_utf8_files.h"
#undef fopen
#undef freopen
#undef remove
#undef rename

#include <errno.h>
#include <io.h>
#include <stdlib.h>
#include <wchar.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* The wide form of a UTF-8 string (free it), or NULL if it is not UTF-8. */
static wchar_t* Widen(const char* text) {
  int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
  if (length <= 0) return NULL;
  wchar_t* wide = (wchar_t*)malloc(sizeof(wchar_t) * (size_t)length);
  if (wide && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, length) != length) {
    free(wide);
    wide = NULL;
  }
  return wide;
}

/* Frees both, keeping errno for Lua's error message. */
static void FreeBoth(wchar_t* a, wchar_t* b) {
  int saved = errno;
  free(a);
  free(b);
  errno = saved;
}

FILE* wml_lua_fopen(const char* name, const char* mode) {
  wchar_t* wide_name = Widen(name);
  wchar_t* wide_mode = Widen(mode);
  FILE* file = wide_name && wide_mode ? _wfopen(wide_name, wide_mode) : fopen(name, mode);
  FreeBoth(wide_name, wide_mode);
  return file;
}

FILE* wml_lua_freopen(const char* name, const char* mode, FILE* stream) {
  wchar_t* wide_name = Widen(name);
  wchar_t* wide_mode = Widen(mode);
  FILE* file = wide_name && wide_mode ? _wfreopen(wide_name, wide_mode, stream) : freopen(name, mode, stream);
  FreeBoth(wide_name, wide_mode);
  return file;
}

int wml_lua_remove(const char* name) {
  wchar_t* wide_name = Widen(name);
  int result = wide_name ? _wremove(wide_name) : remove(name);
  FreeBoth(wide_name, NULL);
  return result;
}

int wml_lua_rename(const char* from, const char* to) {
  wchar_t* wide_from = Widen(from);
  wchar_t* wide_to = Widen(to);
  int result = wide_from && wide_to ? _wrename(wide_from, wide_to) : rename(from, to);
  FreeBoth(wide_from, wide_to);
  return result;
}
