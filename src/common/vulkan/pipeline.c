#include "pipeline.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "../file_view.h"
#include "../log.h"

static const char s_channel[] = "Vulkan";

#define ALL_COLORS \
   (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)

/* Pipelines */

void vulkan_constants_add(vulkan_constants_t *constants, uint32_t id, uint32_t value)
{
   VkSpecializationMapEntry *entry = &constants->entries[constants->count];
   entry->constantID = id;
   entry->offset     = constants->count * (uint32_t)sizeof(uint32_t);
   entry->size       = sizeof(uint32_t);
   constants->values[constants->count++] = value;
}

void vulkan_pipeline_state_init(vulkan_pipeline_state_t *state, VkPipelineLayout layout, VkRenderPass pass,
      VkShaderModule vertex)
{
   memset(state, 0, sizeof(*state));
   state->layout               = layout;
   state->pass                 = pass;
   state->vertex               = vertex;
   state->samples              = 1;
   state->depth_op             = VK_COMPARE_OP_ALWAYS;
   state->blend.colorWriteMask = ALL_COLORS;
}

void vulkan_pipeline_state_blend(vulkan_pipeline_state_t *state, VkBlendFactor source, VkBlendFactor destination,
      bool subtract)
{
   state->blend.blendEnable         = VK_TRUE;
   state->blend.srcColorBlendFactor = source;
   state->blend.dstColorBlendFactor = destination;
   state->blend.colorBlendOp        = subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
   state->blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
   state->blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
   state->blend.alphaBlendOp        = VK_BLEND_OP_ADD;
}

static void set_stage(VkPipelineShaderStageCreateInfo *stage, VkSpecializationInfo *info, VkShaderStageFlagBits bit,
      VkShaderModule module, const vulkan_constants_t *constants)
{
   stage->sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stage->stage  = bit;
   stage->module = module;
   stage->pName  = "main";
   if (constants->count == 0)
      return;
   info->mapEntryCount        = constants->count;
   info->pMapEntries          = constants->entries;
   info->dataSize             = constants->count * sizeof(uint32_t);
   info->pData                = constants->values;
   stage->pSpecializationInfo = info;
}

VkPipeline vulkan_pipeline_create(const vulkan_pipeline_state_t *state, VkPipelineCache cache)
{
   static const VkDynamicState s_dynamic[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   static const VkPipelineDynamicStateCreateInfo s_dynamic_info =
   {
      VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, s_dynamic
   };
   static const VkPipelineViewportStateCreateInfo s_viewport_info =
   {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL
   };
   static const VkPipelineVertexInputStateCreateInfo s_no_input =
   {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL
   };
   static const VkPipelineInputAssemblyStateCreateInfo s_assembly =
   {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      VK_FALSE
   };
   VkPipelineShaderStageCreateInfo        stages[2];
   VkSpecializationInfo                   constants[2];
   VkPipelineRasterizationStateCreateInfo raster;
   VkPipelineMultisampleStateCreateInfo   multisample;
   VkPipelineDepthStencilStateCreateInfo  depth;
   VkPipelineColorBlendStateCreateInfo    blend;
   VkGraphicsPipelineCreateInfo           info;
   VkPipeline                             pipeline;

   memset(stages, 0, sizeof(stages));
   memset(constants, 0, sizeof(constants));
   memset(&raster, 0, sizeof(raster));
   memset(&multisample, 0, sizeof(multisample));
   memset(&depth, 0, sizeof(depth));
   memset(&blend, 0, sizeof(blend));
   memset(&info, 0, sizeof(info));

   set_stage(&stages[0], &constants[0], VK_SHADER_STAGE_VERTEX_BIT, state->vertex, &state->vertex_constants);
   set_stage(&stages[1], &constants[1], VK_SHADER_STAGE_FRAGMENT_BIT, state->fragment, &state->fragment_constants);

   raster.sType                     = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
   raster.polygonMode               = VK_POLYGON_MODE_FILL;
   raster.cullMode                  = VK_CULL_MODE_NONE;
   raster.frontFace                 = VK_FRONT_FACE_CLOCKWISE;
   raster.lineWidth                 = 1.0f;
   multisample.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
   multisample.rasterizationSamples = (VkSampleCountFlagBits)state->samples;
   multisample.sampleShadingEnable  = state->sample_shading;
   multisample.minSampleShading     = (state->samples > 1) ? 1.0f : 0.0f;
   depth.sType                      = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
   depth.depthTestEnable            = state->depth;
   depth.depthWriteEnable           = state->depth;
   depth.depthCompareOp             = state->depth_op;
   blend.sType                      = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
   blend.attachmentCount            = state->no_colors ? 0u : 1u;
   blend.pAttachments               = &state->blend;
   blend.blendConstants[3]          = state->blend_alpha;

   info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
   info.stageCount          = 2;
   info.pStages             = stages;
   info.pVertexInputState   = state->input ? state->input : &s_no_input;
   info.pInputAssemblyState = &s_assembly;
   info.pViewportState      = &s_viewport_info;
   info.pRasterizationState = &raster;
   info.pMultisampleState   = &multisample;
   info.pDepthStencilState  = &depth;
   info.pColorBlendState    = &blend;
   info.pDynamicState       = &s_dynamic_info;
   info.layout              = state->layout;
   info.renderPass          = state->pass;
   if (!vulkan_check(vkCreateGraphicsPipelines(g_vulkan.device, cache, 1, &info, NULL, &pipeline),
            "vkCreateGraphicsPipelines"))
      return VK_NULL_HANDLE;
   return pipeline;
}

/* Layouts, samplers and sets */

VkDescriptorSetLayout vulkan_set_layout_create(const VkDescriptorSetLayoutBinding *bindings, uint32_t count)
{
   VkDescriptorSetLayoutCreateInfo info;
   VkDescriptorSetLayout           layout;

   info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   info.pNext        = NULL;
   info.flags        = 0;
   info.bindingCount = count;
   info.pBindings    = bindings;
   if (!vulkan_check(vkCreateDescriptorSetLayout(g_vulkan.device, &info, NULL, &layout),
            "vkCreateDescriptorSetLayout"))
      return VK_NULL_HANDLE;
   return layout;
}

VkPipelineLayout vulkan_pipeline_layout_create(VkDescriptorSetLayout set, VkShaderStageFlags push_stages,
      uint32_t push_size)
{
   VkPipelineLayoutCreateInfo info;
   VkPushConstantRange        range;
   VkPipelineLayout           layout;

   range.stageFlags            = push_stages;
   range.offset                = 0;
   range.size                  = push_size;
   info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   info.pNext                  = NULL;
   info.flags                  = 0;
   info.setLayoutCount         = (set != VK_NULL_HANDLE) ? 1u : 0u;
   info.pSetLayouts            = &set;
   info.pushConstantRangeCount = push_stages ? 1u : 0u;
   info.pPushConstantRanges    = &range;
   if (!vulkan_check(vkCreatePipelineLayout(g_vulkan.device, &info, NULL, &layout), "vkCreatePipelineLayout"))
      return VK_NULL_HANDLE;
   return layout;
}

VkSampler vulkan_sampler_create(VkFilter filter, bool mipmaps, VkSamplerAddressMode mode)
{
   VkSamplerCreateInfo info;
   VkSampler           sampler;

   memset(&info, 0, sizeof(info));
   info.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   info.magFilter    = filter;
   info.minFilter    = filter;
   info.mipmapMode   = mipmaps ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
   info.maxLod       = mipmaps ? VK_LOD_CLAMP_NONE : 0.0f;
   info.addressModeU = mode;
   info.addressModeV = mode;
   info.addressModeW = mode;
   if (!vulkan_check(vkCreateSampler(g_vulkan.device, &info, NULL, &sampler), "vkCreateSampler"))
      return VK_NULL_HANDLE;
   return sampler;
}

VkDescriptorPool vulkan_descriptor_pool_create(const VkDescriptorPoolSize *sizes, uint32_t num_sizes,
      uint32_t num_sets)
{
   VkDescriptorPoolCreateInfo info;
   VkDescriptorPool           pool;

   info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   info.pNext         = NULL;
   info.flags         = 0;
   info.maxSets       = num_sets;
   info.poolSizeCount = num_sizes;
   info.pPoolSizes    = sizes;
   if (!vulkan_check(vkCreateDescriptorPool(g_vulkan.device, &info, NULL, &pool), "vkCreateDescriptorPool"))
      return VK_NULL_HANDLE;
   return pool;
}

VkDescriptorSet vulkan_descriptor_set_allocate(VkDescriptorPool pool, VkDescriptorSetLayout layout)
{
   VkDescriptorSetAllocateInfo info;
   VkDescriptorSet             set;

   info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   info.pNext              = NULL;
   info.descriptorPool     = pool;
   info.descriptorSetCount = 1;
   info.pSetLayouts        = &layout;
   if (!vulkan_check(vkAllocateDescriptorSets(g_vulkan.device, &info, &set), "vkAllocateDescriptorSets"))
      return VK_NULL_HANDLE;
   return set;
}

void vulkan_descriptor_set_texture(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler)
{
   VkDescriptorImageInfo image;
   VkWriteDescriptorSet  write;

   image.sampler         = sampler;
   image.imageView       = view;
   image.imageLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   memset(&write, 0, sizeof(write));
   write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   write.dstSet          = set;
   write.dstBinding      = binding;
   write.descriptorCount = 1;
   write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   write.pImageInfo      = &image;
   vkUpdateDescriptorSets(g_vulkan.device, 1, &write, 0, NULL);
}

/* Cache */

VkPipelineCache g_vulkan_pipeline_cache;
static char     s_cache_path[2048]; /* empty if it is not kept */

/* The start of it, which is packed like this whatever the driver */
#define CACHE_HEADER_SIZE (16u + VK_UUID_SIZE)

/* Whether it is from this driver: some crash with another's. */
static bool is_cache_usable(const uint8_t *data, size_t size)
{
   uint32_t header[4]; /* its size, its version, the vendor, the device */

   if (size < CACHE_HEADER_SIZE)
      return false;
   memcpy(header, data, sizeof(header));
   return header[0] >= CACHE_HEADER_SIZE && header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
      header[2] == g_vulkan.properties.vendorID && header[3] == g_vulkan.properties.deviceID &&
      memcmp(data + 16, g_vulkan.properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

static VkPipelineCache create_cache(const void *data, size_t size)
{
   VkPipelineCacheCreateInfo info;
   VkPipelineCache           cache;

   info.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
   info.pNext           = NULL;
   info.flags           = 0;
   info.initialDataSize = size;
   info.pInitialData    = data;
   if (!vulkan_check(vkCreatePipelineCache(g_vulkan.device, &info, NULL, &cache), "vkCreatePipelineCache"))
      return VK_NULL_HANDLE;
   return cache;
}

/* What is in the cache, to be freed; NULL if there is nothing. */
static void *read_cache(size_t *size)
{
   void *data = NULL;

   *size = 0;
   if (g_vulkan_pipeline_cache == VK_NULL_HANDLE ||
         vkGetPipelineCacheData(g_vulkan.device, g_vulkan_pipeline_cache, size, NULL) != VK_SUCCESS || *size == 0 ||
         !(data = malloc(*size)))
   {
      *size = 0;
      return NULL;
   }
   if (vkGetPipelineCacheData(g_vulkan.device, g_vulkan_pipeline_cache, size, data) == VK_SUCCESS)
      return data;
   free(data);
   *size = 0;
   return NULL;
}

void vulkan_pipeline_cache_open(const char *directory)
{
   s_cache_path[0]         = '\0';
   g_vulkan_pipeline_cache = VK_NULL_HANDLE;
   if (directory[0])
   {
      static const char *const old_names[2] = { "vulkan_shaders.idx", "vulkan_shaders.bin" };
      file_view_t file;
      unsigned    i;

      /* From when shaders were compiled at run time */
      for (i = 0; i < 2; i++)
      {
         strlcpy(s_cache_path, directory, sizeof(s_cache_path));
         strlcat(s_cache_path, old_names[i], sizeof(s_cache_path));
         if (path_is_valid(s_cache_path))
            filestream_delete(s_cache_path);
      }

      strlcpy(s_cache_path, directory, sizeof(s_cache_path));
      strlcat(s_cache_path, "vulkan_pipelines.bin", sizeof(s_cache_path));
      /* The driver copies what it keeps, so the file is lent to it. */
      if (file_view_open(&file, s_cache_path))
      {
         if (is_cache_usable(file.data, file.size))
            g_vulkan_pipeline_cache = create_cache(file.data, file.size);
         else
            Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "'%s' is from another driver or damaged",
                  s_cache_path);
         file_view_close(&file);
      }
   }
   if (g_vulkan_pipeline_cache == VK_NULL_HANDLE)
      g_vulkan_pipeline_cache = create_cache(NULL, 0);
}

void vulkan_pipeline_cache_close(void)
{
   if (g_vulkan_pipeline_cache == VK_NULL_HANDLE)
      return;
   if (s_cache_path[0])
   {
      size_t size;
      void  *data = read_cache(&size);
      if (data && !filestream_write_file_atomic(s_cache_path, data, (int64_t)size))
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to write '%s'", s_cache_path);
      free(data);
   }
   vkDestroyPipelineCache(g_vulkan.device, g_vulkan_pipeline_cache, NULL);
   g_vulkan_pipeline_cache = VK_NULL_HANDLE;
}

VkPipelineCache vulkan_pipeline_cache_split(void)
{
   size_t          size;
   void           *data  = read_cache(&size);
   VkPipelineCache cache = create_cache(data, size);
   free(data);
   return cache;
}

void vulkan_pipeline_cache_join(VkPipelineCache cache)
{
   if (cache == VK_NULL_HANDLE)
      return;
   if (g_vulkan_pipeline_cache != VK_NULL_HANDLE)
      vulkan_check(vkMergePipelineCaches(g_vulkan.device, g_vulkan_pipeline_cache, 1, &cache),
            "vkMergePipelineCaches");
   vkDestroyPipelineCache(g_vulkan.device, cache, NULL);
}
