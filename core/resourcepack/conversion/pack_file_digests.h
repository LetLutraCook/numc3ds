#ifndef NUMC3DS_PACK_FILE_DIGESTS_H
#define NUMC3DS_PACK_FILE_DIGESTS_H
#include "pack_input_reader.h"

struct PackFileDigests;
/* inputs must be sorted by path and remain alive only until create returns */
PackFileDigests *pack_file_digests_create(const NativeInput *inputs, u32 prefix);
void pack_file_digests_set(PackFileDigests *files, u32 index, const u8 digest[32]);
int pack_file_digests_find(const PackFileDigests *files, const char *path, u8 digest[32], u32 *bytes);
PackFileDigests *pack_file_digests_scan(const char *directory);
u32 pack_file_digests_count(const PackFileDigests *files);
/* borrowed until the digests are closed */
const char *pack_file_digests_path(const PackFileDigests *files, u32 index);
void pack_file_digests_close(PackFileDigests *files);
const void *pack_file_digests_data(const PackFileDigests *files, u32 *size);
int pack_file_digests_validate(const void *bytes, u32 size);
#endif
