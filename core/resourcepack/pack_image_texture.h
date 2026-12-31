#ifndef NUMC3DS_PACK_IMAGE_TEXTURE_H
#define NUMC3DS_PACK_IMAGE_TEXTURE_H

struct PackTexture;

int pack_image_texture_install();
/* puts a decoded picture into an image container, which owns the copy */
int pack_image_texture_upload(const PackTexture *image, void *container);

#endif
