#ifndef SWANSTATION_VULKAN_PIPELINE_H
#define SWANSTATION_VULKAN_PIPELINE_H

#include "context.h"

RETRO_BEGIN_DECLS

/* Pipelines, and what they need to be made. */

#define VULKAN_MAX_CONSTANTS 10u

/* Specialization constants of 32 bits, which booleans are as well */
typedef struct vulkan_constants
{
   uint32_t                 count;
   uint32_t                 values[VULKAN_MAX_CONSTANTS];
   VkSpecializationMapEntry entries[VULKAN_MAX_CONSTANTS];
} vulkan_constants_t;

void vulkan_constants_add(vulkan_constants_t *constants, uint32_t id, uint32_t value);

/* Triangles, seen from both sides; the viewport and the scissor are set while drawing. */
typedef struct vulkan_pipeline_state
{
   VkPipelineLayout                    layout;
   VkRenderPass                        pass;
   VkShaderModule                      vertex;
   VkShaderModule                      fragment;
   vulkan_constants_t                  vertex_constants;
   vulkan_constants_t                  fragment_constants;
   const VkPipelineVertexInputStateCreateInfo *input; /* NULL if the vertex shader needs none */
   uint32_t                            samples;
   bool                                sample_shading;
   bool                                depth;     /* tested with depth_op and written */
   VkCompareOp                         depth_op;
   bool                                no_colors; /* there is only a depth buffer */
   VkPipelineColorBlendAttachmentState blend;
   float                               blend_alpha; /* the constant */
} vulkan_pipeline_state_t;

/* For one sample, no depth buffer and no blending */
void vulkan_pipeline_state_init(vulkan_pipeline_state_t *state, VkPipelineLayout layout, VkRenderPass pass,
      VkShaderModule vertex);
/* source * color + destination * factor for the colors, or with subtract destination * factor - source * color; the
 * alpha is the source's. */
void vulkan_pipeline_state_blend(vulkan_pipeline_state_t *state, VkBlendFactor source, VkBlendFactor destination,
      bool subtract);
/* NULL if it does not work. */
VkPipeline vulkan_pipeline_create(const vulkan_pipeline_state_t *state, VkPipelineCache cache);

/* Bindings of one descriptor each */
VkDescriptorSetLayout vulkan_set_layout_create(const VkDescriptorSetLayoutBinding *bindings, uint32_t count);
/* With one set, or none if it is NULL, and push constants for those stages, or none if there are not any. */
VkPipelineLayout vulkan_pipeline_layout_create(VkDescriptorSetLayout set, VkShaderStageFlags push_stages,
      uint32_t push_size);
VkSampler vulkan_sampler_create(VkFilter filter, bool mipmaps, VkSamplerAddressMode mode);

/* What the sets are allocated from is destroyed with all of them. */
VkDescriptorPool vulkan_descriptor_pool_create(const VkDescriptorPoolSize *sizes, uint32_t num_sizes,
      uint32_t num_sets);
VkDescriptorSet vulkan_descriptor_set_allocate(VkDescriptorPool pool, VkDescriptorSetLayout layout);
/* A texture to sample in the layout for it */
void vulkan_descriptor_set_texture(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler);

/* The compiled pipelines from last time, and for the next */
extern VkPipelineCache g_vulkan_pipeline_cache;
/* directory ends with a separator; nothing is kept if it is empty. */
void vulkan_pipeline_cache_open(const char *directory);
void vulkan_pipeline_cache_close(void);
/* One of its own for another thread, with what is in there now, and then what that added put back. */
VkPipelineCache vulkan_pipeline_cache_split(void);
void vulkan_pipeline_cache_join(VkPipelineCache cache);

RETRO_END_DECLS

#endif
