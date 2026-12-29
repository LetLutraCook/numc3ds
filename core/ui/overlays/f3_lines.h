#ifndef NUMC3DS_F3_LINES_H
#define NUMC3DS_F3_LINES_H

enum { F3_LINES = 6, F3_LINE_SIZE = 80 };

/* the position lines of Java's F3 screen, 0 when there is no player */
int f3_lines_format(char lines[F3_LINES][F3_LINE_SIZE]);

#endif
