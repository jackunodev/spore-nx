// Direct3D 9 shader bytecode to GLSL.
#pragma once
#include <stdint.h>

enum { SEM_COLOR0 = 16, SEM_FOG = 18, SEM_OTHER = 19, SEM_COUNT = 32 };     // varying slots; 0 to 15 are TEXCOORD0 to 15
typedef struct {
    int ok, pixel, major, minor;
    uint32_t id;                    // set by the caller; the same for the same shader
    uint32_t tokens;                // length in 32-bit words
    uint32_t inputs;                // vertex: registers read. pixel: varying slots read
    uint32_t outputs;               // vertex: varying slots written. pixel: colour outputs written
    uint8_t in_usage[16], in_index[16];     // vertex: semantic of each input register
    uint32_t samplers;              // registers used
    uint8_t sampler_type[16];       // 2 = 2D, 3 = cube, 4 = volume
    int consts;                     // float constants needed, 256 when addressed indirectly
    int uses_int, writes_depth, writes_size;
    int relative_in;                // pixel: reads inputs by index
    uint8_t input_slot[16];         // pixel model 3: varying slot of each input register, 0xff none
    char error[96];
    char *body;                     // GLSL after the declarations; malloc'd
} Shader;

void sh_translate(const uint32_t *code, uint32_t max_tokens, const uint8_t *ps1_types, Shader *out);
// Fixed-function vertex processing, written as a shader. The fields come from the declaration and the render and stage states.
typedef struct {
    uint8_t transformed, normal, size, color[2];     // what the vertices have
    uint8_t tex_size[8];            // components of each texture coordinate set, 0 when absent
    uint8_t coord[8], gen[8];       // for each stage: set to use, and D3DTSS_TCI_ mode (high half of D3DTSS_TEXCOORDINDEX)
    uint8_t matrix[8];              // for each stage: components kept after the texture matrix, 0 without one
    uint8_t lighting, light[8];     // D3DLIGHTTYPE of each enabled light, 0 when off
    uint8_t normalize, specular, local_viewer, source[4];       // colour source of diffuse, ambient, specular, emissive: 0 material, 1 or 2 vertex colour
    uint8_t fog, range_fog, scale_points;                       // fog: 0 none, 1 from the specular alpha, else D3DFOGMODE + 1
} FixedVertex;
typedef struct {
    struct { uint8_t op[2], arg[2][3], temp, tex, project; } stage[8];     // [0] colour, [1] alpha; arg: 1, 2, 0. tex: 2 = 2D, 3 = cube, 4 = volume, 0 none
    uint8_t specular;
} FixedPixel;
enum { FV_WORLD_VIEW_PROJ = 0, FV_WORLD_VIEW = 4, FV_TEX = 8, FV_MATERIAL = 40, FV_AMBIENT = 45, FV_LIGHT = 46, FV_SCREEN = 102, FV_POINT, FV_FOG, FV_NORMAL, FV_COUNT = 108 };   // constants
enum { FP_FACTOR = 0, FP_CONSTANT = 1, FP_COUNT = 9 };
void sh_fixed_vertex(const FixedVertex *k, Shader *out);
void sh_fixed_pixel(const FixedPixel *k, Shader *out);

// Full source. Vertex: `link` is the set of varying slots the pixel shader reads. `variant` is the sum of:
enum { V_ALPHA = 15,                // D3DCMP value of the alpha test (8 = always, no test)
       V_FOG = 1 << 4, V_FOG_MASK = 7 << 4,      // 1 from the vertices, 2 to 4 D3DFOGMODE + 1 from depth
       V_FOG_W = 1 << 7,            // depth fog uses w instead of z
       V_FLAT = 1 << 8, V_SPRITE = 1 << 9,      // flat colours; texture coordinates from the place in the point
       V_CLIP = 1 << 10 };          // clip planes in use
char *sh_source(const Shader *s, uint32_t link, int variant);
