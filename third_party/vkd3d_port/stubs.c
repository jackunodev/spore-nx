/* Parts of vkd3d-shader that HLSL to Direct3D 9 bytecode never needs: other source and target formats, effects, shader model 4
 * and up, disassembly for traces. Everything that could be reached by a wrong request fails with "not implemented". */
#include "hlsl.h"
#include <stdio.h>

#define NONE { return VKD3D_ERROR_NOT_IMPLEMENTED; }
typedef const struct vkd3d_shader_compile_info Info;
typedef struct vkd3d_shader_code Code;
typedef struct vkd3d_shader_message_context Messages;

int dxil_parse(Info *info, uint64_t flags, Messages *m, struct vsir_program *program) NONE
int tpf_parse(Info *info, uint64_t flags, Messages *m, struct vsir_program *program) NONE
int fx_parse(Info *info, Code *out, Messages *m) NONE
int tx_parse(Info *info, Code *out, Messages *m) NONE
int shader_parse_input_signature(const Code *dxbc, Messages *m, struct vsir_signature *signature) NONE
int glsl_compile(struct vsir_program *program, uint64_t flags, const struct vkd3d_shader_scan_combined_resource_sampler_info *samplers,
        Info *info, Code *out, Messages *m) NONE
int spirv_compile(struct vsir_program *program, uint64_t flags, Info *info, Code *out, Messages *m) NONE
int msl_compile(struct vsir_program *program, uint64_t flags, Info *info, Code *out, Messages *m) NONE
int tpf_compile(struct vsir_program *program, uint64_t flags, Info *info, const Code *rdef, Code *out, Messages *m) NONE
enum vkd3d_result d3d_asm_compile(struct vsir_program *program, const struct vsir_compile_info *info, Code *out,
        enum vsir_asm_flags flags, Messages *m) NONE
int hlsl_emit_effect_binary(struct hlsl_ctx *ctx, Code *out) NONE
void vsir_program_trace(struct vsir_program *program) {}
void vkd3d_compute_md5(const void *dxbc, size_t size, uint32_t checksum[4], enum vkd3d_md5_variant variant) { memset(checksum, 0, 16); }

/* States in sampler_state { ... } only matter to effects; shaders ignore them. */
bool hlsl_validate_state_block_entry(struct hlsl_ctx *ctx, struct hlsl_state_block_entry *entry, const struct vkd3d_shader_location *loc) { return true; }

/* Shader model 4 and up; a system value that is not known is reported as an invalid semantic. */
bool sm4_register_from_semantic_name(const struct vkd3d_shader_version *version, const char *name, bool output, enum vsir_register_type *type) { return false; }
bool shader_sm4_is_scalar_register(const struct vsir_operand *reg) { return false; }
bool sm4_sysval_semantic_from_semantic_name(enum vkd3d_shader_sysval_semantic *sysval, const struct vkd3d_shader_version *version, bool compat,
        enum vkd3d_tessellator_domain domain, const char *name, unsigned int index, bool output, bool patch_constant, bool primitive) { return false; }

#ifndef _WIN32
/* No files, no standard streams, no environment: calls are redirected here with the linker's --wrap (build_vkd3d.sh). */
FILE *__wrap_fopen(const char *path, const char *mode) { return NULL; }
int __wrap_fclose(FILE *f) { return 0; }
int __wrap_fileno(FILE *f) { return -1; }
int __wrap_fstat(int fd, void *st) { return -1; }
size_t __wrap_fread(void *p, size_t size, size_t n, FILE *f) { return 0; }
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) { return n; }
int __wrap_vfprintf(FILE *f, const char *fmt, va_list v) { return 0; }
char *__wrap_getenv(const char *name) { return NULL; }
#endif
