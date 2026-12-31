#ifndef NUMC3DS_TERRAIN_MESH_CULLING_H
#define NUMC3DS_TERRAIN_MESH_CULLING_H

#include "terrain_mesh_clusters.h"

enum { TERRAIN_CULL_OUTSIDE, TERRAIN_CULL_INTERSECT, TERRAIN_CULL_INSIDE, TERRAIN_CULL_VIEW_OUTSIDE = 1u << 5 };

struct TerrainMeshCull {
    const TerrainMeshCluster *clusters;
    const TerrainFineCluster *fine;
    TerrainClusterVisibility *visibility;
    unsigned revision, era, margin_index;
    unsigned indices, fine_count, frustums;
    float position[3];
    bool planes_ready;
    float planes[2][5][4];
    float fine_offsets[2][5];
    float margin;
    float local_eye[3];
    int back_faces;
};

void terrain_mesh_culling_prepare(const void *camera);
/* whether the graphics chip skips the back faces of a terrain material */
int terrain_material_one_sided(const void *material);
/* Leaves far away are drawn solid, so a tree stays full although only its fronts are drawn, and near ones keep their back
   sides. With solid leaves off it is the other way round: near ones lose their backs, and far ones show both sides, or the
   sky would come through */
bool terrain_leaf_fronts_only(const void *chunk);
bool terrain_leaf_solid(const void *chunk);
int terrain_mesh_culling_begin(const void *chunk, unsigned layer, const void *material, TerrainMeshCull *out);
unsigned terrain_mesh_culling_front_faces(const TerrainMeshCull *cull, unsigned parent, unsigned children);
unsigned terrain_mesh_culling_children(TerrainMeshCull *cull, unsigned parent);

#endif
