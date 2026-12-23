/* Which processors the threads run on (cores.c). */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void rt_cores_start(void);   /* at the program's start, on its first thread: that one and those it makes are "others" */
void rt_cores_game(void);    /* this thread runs the game's code */
void rt_cores_other(void);   /* this thread, and those it makes, do something else: graphics, sound, input */
void rt_cores_any(void);     /* this thread, and those it makes, may run anywhere (work nobody waits for) */
/* (kernel.c and win32.c are also linked into tests without cores.c) */
#pragma weak rt_cores_game
#pragma weak rt_cores_other
#ifdef __cplusplus
}
#endif
