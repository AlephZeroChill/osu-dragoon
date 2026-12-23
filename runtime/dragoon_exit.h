/* With Dragoon on Windows: a program that ends well first notes what it compiled, for the next start (dragoon_end).
 * ExitProcess runs no exit handlers, so whoever calls it includes this (host.h does) after windows.h.
 * Elsewhere ExitProcess is the runtime's own (linux/win32.c) and does the same. */
#pragma once
#if defined(SSBU_DRAGOON) && defined(_WIN32)
#ifdef __cplusplus
extern "C"
#endif
__declspec(noreturn) void dragoon_exit(unsigned code);
#define ExitProcess(code) dragoon_exit(code)
#endif
