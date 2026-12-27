/* whisper.cpp calls that can throw, made safe for C (speech.c).
 *
 * ggml's Vulkan backend reports a lost or failing device (a driver reset, Windows' TDR) by
 * throwing a vk:: exception from deep inside whisper_full or a model load; whisper.cpp only
 * catches it while reading the model. Thrown through speech.c's C frames it would end the
 * process (std::terminate). Each call here catches anything thrown, sets *threw and fails as
 * whisper does (NULL, nonzero), with what was thrown in err. */
#ifndef SPEECH_GUARD_H
#define SPEECH_GUARD_H

#include <stddef.h>

#include "whisper.h"

#ifdef __cplusplus
extern "C" {
#endif

/* test: throw a std::runtime_error inside the guarded call, to prove the catching */
struct whisper_context *guard_init(struct whisper_model_loader *loader, struct whisper_context_params cp,
                                   int test, int *threw, char *err, size_t cap);
int guard_full(struct whisper_context *ctx, struct whisper_full_params p, const float *samples, int n,
               int test, int *threw, char *err, size_t cap);
/* 1 if a backend of the device can be made (and freed again): whisper.cpp goes on silently on
 * the CPU when it cannot. */
int guard_dev_check(ggml_backend_dev_t dev, int *threw, char *err, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
