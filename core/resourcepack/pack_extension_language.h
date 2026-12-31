#ifndef NUMC3DS_PACK_EXTENSION_LANGUAGE_H
#define NUMC3DS_PACK_EXTENSION_LANGUAGE_H
int pack_extension_language_install();
/* after a server's packs came into use or were left: its names for things are shown only while they are. manager is the
   game's resource pack manager, which knows the language, or null when there are no packs left */
void pack_server_language_changed(void *manager);
#endif
