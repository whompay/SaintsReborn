/* Included first in every Lua source (CMakeLists.txt, wml_lua).
 *
 * Lua opens files with the C runtime's narrow functions, which read a file
 * name in the ANSI code page on Windows. WML gives Lua UTF-8 names (scripts,
 * package.path for require, the mod folder), so in a folder whose name has
 * other characters every script failed to open. These take UTF-8 names and
 * open the file by its wide name; a name that is not UTF-8 goes to the
 * narrow function as before. */
#pragma once

#include <stdio.h>

FILE* wml_lua_fopen(const char* name, const char* mode);
FILE* wml_lua_freopen(const char* name, const char* mode, FILE* stream);
int wml_lua_remove(const char* name);
int wml_lua_rename(const char* from, const char* to);

#define fopen(name, mode) wml_lua_fopen(name, mode)
#define freopen(name, mode, stream) wml_lua_freopen(name, mode, stream)
#define remove(name) wml_lua_remove(name)
#define rename(from, to) wml_lua_rename(from, to)
