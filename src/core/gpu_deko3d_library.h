#ifndef GPU_DEKO3D_LIBRARY_H
#define GPU_DEKO3D_LIBRARY_H

/* deko3d, and drako3d on the Switch 2, are the frontend's, which has the
 * GPU: the core takes their functions from it and links no copy of its own.
 * Weak, so that it still links into a frontend without them;
 * dk3d_library_present() is asked before a context is. */

#include <libretro_deko3d.h>

/* every function of the library gpu_deko3d.c calls */
#define DK3D_LIBRARY(F) \
   F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) \
   F(dkCmdBufBindColorState) F(dkCmdBufBindColorWriteState) \
   F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindImageDescriptorSet) \
   F(dkCmdBufBindRasterizerState) F(dkCmdBufBindRenderTargets) \
   F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) \
   F(dkCmdBufBindStorageBuffers) F(dkCmdBufBindTextures) F(dkCmdBufBindUniformBuffers) \
   F(dkCmdBufBindVtxAttribState) F(dkCmdBufBindVtxBufferState) F(dkCmdBufBindVtxBuffers) \
   F(dkCmdBufClear) F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) \
   F(dkCmdBufCopyImage) F(dkCmdBufCreate) F(dkCmdBufDestroy) F(dkCmdBufDraw) \
   F(dkCmdBufFinishList) F(dkCmdBufPushConstants) F(dkCmdBufReplayCmds) \
   F(dkCmdBufSetScissors) F(dkCmdBufSetViewports) F(dkFenceWait) \
   F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetSize) \
   F(dkImageLayoutInitialize) F(dkMemBlockCreate) F(dkMemBlockDestroy) \
   F(dkMemBlockFlushCpuCache) \
   F(dkMemBlockGetCpuAddr) F(dkMemBlockGetGpuAddr) F(dkQueueCreate) F(dkQueueDestroy) \
   F(dkQueueFlush) F(dkQueueSignalFence) F(dkQueueSubmitCommands) F(dkQueueWaitIdle) \
   F(dkSamplerDescriptorInitialize) F(dkShaderInitialize)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindStorageBuffers
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDraw
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufPushConstants
#pragma weak dkCmdBufReplayCmds
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockFlushCpuCache
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize

#endif
