/* The Vulkan loader for whisper.cpp's Vulkan backend (ggml-vulkan), opened at run time.
 *
 * The program does not link vulkan-1.dll / libvulkan.so.1, so it starts where there is none.
 * ggml-vulkan gets every Vulkan function through vkGetInstanceProcAddr, which the build renames
 * to tapes_vkGetInstanceProcAddr (vkload.c): that opens the loader the first time it is asked
 * and answers NULL for everything when it is not there or not allowed, which ggml takes as
 * "no Vulkan" (no device; whisper runs on the CPU). */
#ifndef SPEECH_VKLOAD_H
#define SPEECH_VKLOAD_H

/* Whether the loader may be opened (default 1). Only before ggml first asks for it: ggml
 * looks for its devices once per process. */
void vkload_allow(int on);
/* 1 once the loader was opened, 0 if it was not (yet, not allowed, or not there). */
int vkload_opened(void);

#endif
