#ifndef NUMC3DS_BLOCK_EDIT_SCHEDULE_H
#define NUMC3DS_BLOCK_EDIT_SCHEDULE_H

int block_edit_schedule_install();
/* call before a dimension frees its chunks */
void block_edit_schedule_release_dimension(const void *dimension);

#endif
