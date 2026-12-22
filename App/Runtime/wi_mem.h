// What the app's memory is made of while a program runs (-wine-mem-log=<MB>).
#ifndef WI_MEM_H
#define WI_MEM_H
/// Starts a thread that looks four times a second and logs a breakdown each time the footprint has
/// grown by another `step_mb`. Until wi_mem_watch_stop().
void wi_mem_watch(int step_mb);
/// Stops it; logs the peak that the system has recorded for the app.
void wi_mem_watch_stop(void);
#endif
