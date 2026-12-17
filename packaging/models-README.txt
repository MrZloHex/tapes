Speech models for Tapes
=======================

Tapes transcribes with whisper.cpp models: files named ggml-<name>.bin.
Put one or more of them in this folder (or in the "models" folder inside your
library folder) and Tapes finds them; [m] in the library, or the SETTINGS page,
chooses between them.

The models are published by the whisper.cpp project:
https://huggingface.co/ggerganov/whisper.cpp/tree/main

  ggml-small-q5_1.bin   190 MB  good text, about 1-3x real time on a slow laptop
  ggml-base.bin         148 MB  quick, rougher text
  ggml-medium-q5_0.bin  539 MB  better text, slow without a fast processor
  ggml-large-v3-turbo-q5_0.bin  574 MB  best text, slow on a slow laptop

The speech detector next to this folder (ggml-silero-*.bin) is not a speech
model; leave it where it is.
