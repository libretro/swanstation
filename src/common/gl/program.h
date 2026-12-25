#ifndef SWANSTATION_GL_PROGRAM_H
#define SWANSTATION_GL_PROGRAM_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "loader.h"

RETRO_BEGIN_DECLS

/* Vertex and fragment shaders linked to a program, by its OpenGL name. */

/* Whether shaders say themselves where attributes, outputs, samplers and uniform blocks go. */
bool gl_shaders_have_binding_layout(void);

/* A program that is not linked yet, so that attributes and outputs can be bound; 0 if a shader does not compile. */
GLuint gl_program_compile(const char *vertex, uint32_t vertex_length, const char *fragment, uint32_t fragment_length);
/* False if it does not link, and the program is gone. */
bool gl_program_link(GLuint program);

/* Of a program that is not linked: where fragment shader outputs go. Indexed ones are the sources of a blend. */
void gl_program_bind_output(GLuint program, const char *name);
void gl_program_bind_indexed_output(GLuint program, GLuint index, const char *name);
/* Of a linked one. A name it does not have is ignored; the second makes it the one in use. */
void gl_program_bind_uniform_block(GLuint program, const char *name, GLuint index);
void gl_program_set_sampler(GLuint program, const char *name, GLint unit);

/* Makes it the one in use, if it is not. */
void gl_program_use(GLuint program);
/* The frontend, or whoever else, may have used another one. */
void gl_program_forget(void);
/* 0 is fine. */
void gl_program_delete(GLuint *program);

RETRO_END_DECLS

#endif
