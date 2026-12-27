#ifndef NUMC3DS_MEMORY_GUARD_H
#define NUMC3DS_MEMORY_GUARD_H

int memory_guard_install();
/* once per frame on the main thread */
void memory_guard_frame(void *player);

#endif
