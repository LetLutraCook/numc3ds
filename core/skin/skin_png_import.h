#ifndef NUMC3DS_SKIN_PNG_IMPORT_H
#define NUMC3DS_SKIN_PNG_IMPORT_H

#define NUMC3DS_CONVERTED_SKINS_DIR "sdmc:/Minecraft 3DS/skins/converted"

/* writes the PNG as a .3dst for the game's own loader and leaves the PNG alone, a skin with its own 3D model keeps its
   pixels as they are */
int skin_png_import(const char *png_path, const char *texture_path, int own_model, int *slim_arms);

#endif
