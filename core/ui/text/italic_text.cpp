#include "italic_text.h"
#include "hook_manager.h"
#include "seams.h"
#include "rt.h"

/* The game leans each letter by one pixel up and down over the height of its own picture. Short letters lean more than
   tall ones, and in capitals two rows land exactly between two pixels, where the GPU picks a side at random.
   Lean every letter by the same amount around the line it stands on instead. */
namespace {
constexpr float LEAN = 0.2f;
/* one pixel left at the line, and a bit less so that no row ends up between two pixels */
constexpr float LINE_SHIFT = -0.95f;
constexpr int LINE_BELOW_TOP = 8;
/* keeps the stored line above 1, the game's own mark for an italic letter */
constexpr int LINE_BIAS = 4096;

struct GlyphQuad {
    float x, y, width, height;
    float u, v, u_size, v_size;
    int italic;
};
static_assert(sizeof(GlyphQuad) == 0x24);

using AddGlyph = float (*)(void *, void *, u32, const Color *, float, float, int);
using AddVertex = void (*)(void *, float, float, float, float, float);

float add_glyph(void *font, void *quads, u32 codepoint, const Color *color, float x, float y, int italic) {
    if (italic) {
        italic = static_cast<int>(y) + LINE_BELOW_TOP + LINE_BIAS;
    }
    return reinterpret_cast<AddGlyph>(SEAM_Font_addGlyphQuad)(font, quads, codepoint, color, x, y, italic);
}
}  // namespace

extern "C" [[gnu::used]] void italic_text_vertex(void *tessellator, const GlyphQuad *quad, float x, float y, float z,
                                                 float u, float v) {
    if (quad->italic > 1) {
        const float moved = static_cast<float>(quad->italic);
        /* take back the game's own shift: left at the bottom, right at the top */
        x += y > quad->y ? moved : -moved;
        x += (static_cast<float>(quad->italic - LINE_BIAS) - y) * LEAN + LINE_SHIFT;
    }
    reinterpret_cast<AddVertex>(SEAM_Tessellator_vertexUVFloats)(tessellator, x, y, z, u, v);
}

/* r4 points to the quad in the game's vertex loop */
[[gnu::naked]] static void vertex_call() {
    __asm__ volatile(
        "mov r1, r4\n"
        "b italic_text_vertex\n");
}

int italic_text_install() {
    static constexpr struct {
        u32 address, expected;
    } vertices[] = {{SEAM_Font_glyphVertexCall0, 0xEBF15936u},
                    {SEAM_Font_glyphVertexCall1, 0xEBF1591Fu},
                    {SEAM_Font_glyphVertexCall2, 0xEBF1590Cu},
                    {SEAM_Font_glyphVertexCall3, 0xEBF158FDu}},
      glyphs[] = {{SEAM_Font_addGlyphCall, 0xEB06F804u}, {SEAM_Font_addBoldGlyphCall, 0xEB06F7F4u}};
    /* the vertex calls go first: they leave the game's own mark alone */
    for (const auto &call : vertices) {
        const int result = hook_manager_patch_call(call.address, call.expected, reinterpret_cast<u32>(vertex_call));
        if (result) {
            return result;
        }
    }
    for (const auto &call : glyphs) {
        const int result = hook_manager_patch_call(call.address, call.expected, reinterpret_cast<u32>(add_glyph));
        if (result) {
            return result;
        }
    }
    return 0;
}
