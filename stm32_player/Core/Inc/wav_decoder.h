#ifndef WAV_DECODER_H
#define WAV_DECODER_H

#include "decoder.h"

extern const Decoder wav_decoder;

int wav_read_info(FIL* file, AudioInfo* info, const char* filename);
uint32_t wav_get_pos_sec(void);
int wav_seek(uint32_t sec);

#endif // WAV_DECODER_H
