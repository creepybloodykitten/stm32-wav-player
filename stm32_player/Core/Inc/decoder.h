#ifndef DECODER_H
#define DECODER_H

#include "fatfs.h"
#include <stdint.h>

typedef struct {
    uint32_t sample_rate;
    uint16_t num_channels;
    uint16_t bits_per_sample;
    uint32_t total_samples; 
    char title[80];  
    char artist[80];
    uint32_t duration_sec;
    uint32_t data_offset;
    uint32_t byte_rate;
} AudioInfo;


typedef struct Decoder {
    const char* name; 
    int (*can_handle)(const char* filename);
    int (*open)(FIL* file, AudioInfo* info,const char* filename);
    uint32_t (*decode)(void* pcm_buffer, uint32_t bytes_to_decode);
    void (*close)(void);
    uint32_t (*get_pos_sec)(void);
    int (*seek)(uint32_t sec);
} Decoder;

#endif // DECODER_H
