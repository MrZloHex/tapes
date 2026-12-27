/* guard.h: the whisper.cpp calls that can throw, caught. The only C++ of Tapes' own. */
#include "guard.h"

#include <cstdio>
#include <exception>
#include <stdexcept>

#include "ggml-backend.h"

static void said(char *err, size_t cap, const char *what)
{
    if (err && cap) std::snprintf(err, cap, "%s", what && what[0] ? what : "unknown error");
}

extern "C" struct whisper_context *guard_init(struct whisper_model_loader *loader, struct whisper_context_params cp,
                                              int test, int *threw, char *err, size_t cap)
{
    *threw = 0;
    try {
        if (test) throw std::runtime_error("test: the device was lost while loading");
        return whisper_init_with_params(loader, cp);
    } catch (const std::exception &e) {
        said(err, cap, e.what());
    } catch (...) {
        said(err, cap, NULL);
    }
    *threw = 1;
    return NULL;
}

/* test: thrown from inside whisper_full (as the Vulkan code throws), through whisper.cpp's frames */
static bool throw_in_encoder(struct whisper_context *, struct whisper_state *, void *)
{
    throw std::runtime_error("test: the device was lost");
}

extern "C" int guard_full(struct whisper_context *ctx, struct whisper_full_params p, const float *samples, int n,
                          int test, int *threw, char *err, size_t cap)
{
    *threw = 0;
    try {
        if (test) p.encoder_begin_callback = throw_in_encoder;
        return whisper_full(ctx, p, samples, n);
    } catch (const std::exception &e) {
        said(err, cap, e.what());
    } catch (...) {
        said(err, cap, NULL);
    }
    *threw = 1;
    return -1;
}

extern "C" int guard_dev_check(ggml_backend_dev_t dev, int *threw, char *err, size_t cap)
{
    *threw = 0;
    try {
        ggml_backend_t b = ggml_backend_dev_init(dev, NULL);
        if (!b) {
            said(err, cap, "its backend could not be made");
            return 0;
        }
        ggml_backend_free(b);
        return 1;
    } catch (const std::exception &e) {
        said(err, cap, e.what());
    } catch (...) {
        said(err, cap, NULL);
    }
    *threw = 1;
    return 0;
}
