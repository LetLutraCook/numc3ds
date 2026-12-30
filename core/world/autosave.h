#ifndef NUMC3DS_AUTOSAVE_H
#define NUMC3DS_AUTOSAVE_H

/* VIDEO_AUTOSAVE is an index into the choices */
constexpr unsigned autosave_choices = 6;

int autosave_install();
/* 0 is off */
int autosave_minutes(int choice);

#endif
