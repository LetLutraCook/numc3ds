#ifndef NUMC3DS_HELD_LIGHT_H
#define NUMC3DS_HELD_LIGHT_H

/* A glowing block in the hand or on the ground lights up what is around the camera */
int held_light_install();
/* once a frame, before anything is drawn */
void held_light_prepare(const float *eye);
/* hands the light to the terrain shaders, before each pass */
void held_light_bind();
/* and the dropped lights that reach a section, before it is drawn */
void held_light_section(const void *chunk);

#endif
