/* OpenGL and OpenGL ES entry points and capabilities, resolved through
 * the frontend's get_proc_address at run time: one build serves either
 * kind of context and links against no GL library.
 *
 * The entry points glsym declares come from it. The ones it leaves to
 * the platform's GL library (OpenGL 1.1), and the OpenGL ES extension
 * spellings no desktop header has, are declared and resolved here. */
#ifndef SWANSTATION_GL_LOADER_H
#define SWANSTATION_GL_LOADER_H

#include <boolean.h>
#include <glsym/glsym.h>

RETRO_BEGIN_DECLS

/* What the context is: its version, as the kind of context it is, and
 * the extensions it lists. A desktop context sets no es_version, an
 * OpenGL ES one no version. */
struct gl_loader_caps
{
   bool version_3_0;
   bool version_3_1;
   bool version_3_2;
   bool version_3_3;
   bool version_4_0;
   bool version_4_3;
   bool version_4_4;
   bool version_4_5;
   bool es_version_2_0;
   bool es_version_3_0;
   bool es_version_3_1;
   bool es_version_3_2;
   bool ARB_blend_func_extended;
   bool ARB_buffer_storage;
   bool ARB_clip_control;
   bool ARB_explicit_attrib_location;
   bool ARB_explicit_uniform_location;
   bool ARB_get_program_binary;
   bool ARB_sample_shading;
   bool ARB_shader_storage_buffer_object;
   bool ARB_shading_language_420pack;
   bool ARB_texture_storage;
   bool ARB_uniform_buffer_object;
   bool EXT_blend_func_extended;
   bool EXT_buffer_storage;
   bool EXT_clip_control;
   bool EXT_copy_image;
   bool KHR_debug;
   bool OES_copy_image;
};

extern struct gl_loader_caps gl_caps;

#ifndef GL_LOWER_LEFT
#define GL_LOWER_LEFT 0x8CA1
#endif
#ifndef GL_UPPER_LEFT
#define GL_UPPER_LEFT 0x8CA2
#endif
#ifndef GL_NEGATIVE_ONE_TO_ONE
#define GL_NEGATIVE_ONE_TO_ONE 0x935E
#endif

/* Resolves every entry point through @proc and reads the context's
 * capabilities; the context must be current. @gles says which kind it
 * is. False when the entry points every context has are not there. */
bool gl_loader_init(rglgen_proc_address_t proc, bool gles);

#define GL_LOADER_ENTRY_POINTS(X) \
   X(void,            BindTexture,   (GLenum target, GLuint texture)) \
   X(void,            Clear,         (GLbitfield mask)) \
   X(void,            ClearColor,    (GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)) \
   X(void,            ClearDepth,    (GLdouble depth)) \
   X(void,            ColorMask,     (GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha)) \
   X(void,            DeleteTextures, (GLsizei n, const GLuint *textures)) \
   X(void,            DepthFunc,     (GLenum func)) \
   X(void,            DepthMask,     (GLboolean flag)) \
   X(void,            Disable,       (GLenum cap)) \
   X(void,            DrawArrays,    (GLenum mode, GLint first, GLsizei count)) \
   X(void,            Enable,        (GLenum cap)) \
   X(void,            GenTextures,   (GLsizei n, GLuint *textures)) \
   X(GLenum,          GetError,      (void)) \
   X(void,            GetIntegerv,   (GLenum pname, GLint *data)) \
   X(const GLubyte *, GetString,     (GLenum name)) \
   X(void,            PixelStorei,   (GLenum pname, GLint param)) \
   X(void,            ReadPixels,    (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels)) \
   X(void,            Scissor,       (GLint x, GLint y, GLsizei width, GLsizei height)) \
   X(void,            TexImage2D,    (GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels)) \
   X(void,            TexParameteri, (GLenum target, GLenum pname, GLint param)) \
   X(void,            TexSubImage2D, (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)) \
   X(void,            Viewport,      (GLint x, GLint y, GLsizei width, GLsizei height)) \
   X(void,            BindFragDataLocationIndexedEXT, (GLuint program, GLuint colorNumber, GLuint index, const GLchar *name)) \
   X(void,            BufferStorageEXT, (GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)) \
   X(void,            ClipControl,   (GLenum origin, GLenum depth)) \
   X(void,            ClipControlEXT, (GLenum origin, GLenum depth)) \
   X(void,            CopyImageSubDataEXT, (GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ, GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth)) \
   X(void,            CopyImageSubDataOES, (GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ, GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth)) \
   X(void,            DebugMessageCallbackKHR, (RGLGENGLDEBUGPROC callback, const void *userParam))

#define GL_LOADER_DECLARE(ret, name, args) extern ret (APIENTRY *gl_loader_##name) args;
GL_LOADER_ENTRY_POINTS(GL_LOADER_DECLARE)
#undef GL_LOADER_DECLARE

#define glBindTexture                    gl_loader_BindTexture
#define glClear                          gl_loader_Clear
#define glClearColor                     gl_loader_ClearColor
#define glClearDepth                     gl_loader_ClearDepth
#define glColorMask                      gl_loader_ColorMask
#define glDeleteTextures                 gl_loader_DeleteTextures
#define glDepthFunc                      gl_loader_DepthFunc
#define glDepthMask                      gl_loader_DepthMask
#define glDisable                        gl_loader_Disable
#define glDrawArrays                     gl_loader_DrawArrays
#define glEnable                         gl_loader_Enable
#define glGenTextures                    gl_loader_GenTextures
#define glGetError                       gl_loader_GetError
#define glGetIntegerv                    gl_loader_GetIntegerv
#define glGetString                      gl_loader_GetString
#define glPixelStorei                    gl_loader_PixelStorei
#define glReadPixels                     gl_loader_ReadPixels
#define glScissor                        gl_loader_Scissor
#define glTexImage2D                     gl_loader_TexImage2D
#define glTexParameteri                  gl_loader_TexParameteri
#define glTexSubImage2D                  gl_loader_TexSubImage2D
#define glViewport                       gl_loader_Viewport
#define glBindFragDataLocationIndexedEXT gl_loader_BindFragDataLocationIndexedEXT
#define glBufferStorageEXT               gl_loader_BufferStorageEXT
#define glClipControl                    gl_loader_ClipControl
#define glClipControlEXT                 gl_loader_ClipControlEXT
#define glCopyImageSubDataEXT            gl_loader_CopyImageSubDataEXT
#define glCopyImageSubDataOES            gl_loader_CopyImageSubDataOES
#define glDebugMessageCallbackKHR        gl_loader_DebugMessageCallbackKHR

RETRO_END_DECLS

#endif
