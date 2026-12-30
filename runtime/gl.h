// The OpenGL 4.3 functions used, with their argument kinds for the PC emulator (tools/gl.py):
// i 32-bit, l 64-bit or offset, f float, p pointer to memory. The first letter is the result, v for none.
#pragma once
#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>
#ifndef GL_TEXTURE_SRGB_DECODE_EXT
#define GL_TEXTURE_SRGB_DECODE_EXT 0x8A48
#define GL_DECODE_EXT 0x8A49
#define GL_SKIP_DECODE_EXT 0x8A4A
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT 0x8C4D
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT 0x8C4E
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT 0x8C4F
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#define GL_FUNCTIONS(X) \
    X(glGetString, "pi") X(glGetError, "i") X(glGetIntegerv, "vip") X(glEnable, "vi") X(glDisable, "vi") X(glFinish, "v") X(glFlush, "v") \
    X(glViewport, "viiii") X(glScissor, "viiii") X(glDepthRangef, "vff") X(glDepthFunc, "vi") X(glDepthMask, "vi") X(glColorMaski, "viiiii") \
    X(glCullFace, "vi") X(glFrontFace, "vi") X(glPolygonMode, "vii") X(glPolygonOffset, "vff") X(glBlendFuncSeparate, "viiii") \
    X(glBlendEquationSeparate, "vii") X(glBlendColor, "vffff") X(glStencilFuncSeparate, "viiii") X(glStencilOpSeparate, "viiii") \
    X(glStencilMaskSeparate, "vii") X(glStencilMask, "vi") X(glClearColor, "vffff") X(glClearDepthf, "vf") X(glClearStencil, "vi") X(glClear, "vi") \
    X(glClearBufferfv, "viip") X(glPointSize, "vf") X(glProvokingVertex, "vi") X(glPixelStorei, "vii") \
    X(glGenTextures, "vip") X(glDeleteTextures, "vip") X(glBindTexture, "vii") X(glActiveTexture, "vi") X(glTexParameteri, "viii") \
    X(glTexParameteriv, "viip") X(glTexStorage2D, "viiiii") X(glTexStorage3D, "viiiiii") X(glTexSubImage2D, "viiiiiiiip") \
    X(glTexSubImage3D, "viiiiiiiiiip") X(glCompressedTexSubImage2D, "viiiiiiiip") X(glCompressedTexSubImage3D, "viiiiiiiiiip") \
    X(glGenerateMipmap, "vi") X(glGetTexImage, "viiiip") X(glReadPixels, "viiiiiip") X(glReadBuffer, "vi") X(glDrawBuffers, "vip") \
    X(glCopyImageSubData, "viiiiiiiiiiiiiii") \
    X(glGenSamplers, "vip") X(glBindSampler, "vii") X(glSamplerParameteri, "viii") X(glSamplerParameterf, "viif") X(glSamplerParameterfv, "viip") \
    X(glGenBuffers, "vip") X(glDeleteBuffers, "vip") X(glBindBuffer, "vii") X(glBufferData, "vilpi") X(glBufferSubData, "villp") \
    X(glBindBufferBase, "viii") X(glBindBufferRange, "viiill") \
    X(glGenVertexArrays, "vip") X(glBindVertexArray, "vi") X(glEnableVertexAttribArray, "vi") X(glDisableVertexAttribArray, "vi") \
    X(glVertexAttribPointer, "viiiiil") X(glVertexAttribDivisor, "vii") X(glVertexAttrib4f, "viffff") \
    X(glCreateShader, "ii") X(glDeleteShader, "vi") X(glShaderSource, "viiPp") X(glCompileShader, "vi") X(glGetShaderiv, "viip") \
    X(glGetShaderInfoLog, "viipp") X(glCreateProgram, "i") X(glAttachShader, "vii") X(glLinkProgram, "vi") X(glGetProgramiv, "viip") \
    X(glGetProgramInfoLog, "viipp") X(glUseProgram, "vi") X(glDeleteProgram, "vi") \
    X(glGetProgramBinary, "viippp") X(glProgramBinary, "viipi") X(glProgramParameteri, "viii") X(glGetStringi, "pii") X(glGetFramebufferAttachmentParameteriv, "viiip") \
    X(glGenFramebuffers, "vip") X(glDeleteFramebuffers, "vip") X(glBindFramebuffer, "vii") X(glFramebufferTexture2D, "viiiii") \
    X(glFramebufferTextureLayer, "viiiii") X(glCheckFramebufferStatus, "ii") X(glBlitFramebuffer, "viiiiiiiiii") \
    X(glDrawArrays, "viii") X(glDrawArraysInstanced, "viiii") X(glDrawElementsBaseVertex, "viiili") X(glDrawElementsInstancedBaseVertex, "viiilii") \
    X(glGenQueries, "vip") X(glDeleteQueries, "vip") X(glBeginQuery, "vii") X(glEndQuery, "vi") X(glGetQueryObjectuiv, "viip")

// platform side
int host_gl_start(void);                    // creates the context on the calling thread
void host_gl_present(unsigned framebuffer, int w, int h);
