#ifndef _PLAYER_H_
#define _PLAYER_H_

#include "fatfs.h"
#include <stdint.h>
#include <stdbool.h>

#define MAX_SONGS 50

typedef struct {
    char name[64]; 
    char title[64];
    char artist[64];
    uint32_t duration_sec;
} Song;

void Player_Init(void);
void Player_GetDiskInfo(void);
void Player_ListFiles(void);
void Player_ExecuteCommand(const char* cmd);
int Player_Play(int track_index);
void Player_Pause(void);

void Player_Process(void);
void Player_Stop(void);

void Player_TogglePause(void);
void Player_Next(void);
void Player_Prev(void);
void Player_Seek(uint32_t sec);
void Player_SetVolume(uint8_t vol_percent);
uint8_t Player_GetVolume(void);
bool Player_IsPlaying(void);
bool Player_IsPaused(void);
uint32_t Player_GetPositionSec(void);
int Player_GetCurrentTrack(void);

void Button_Process(void);
void Player_HandleHotSwap(void);

// Телеметрия для ESP32 (по UART1)
void Player_SendTelemetry(const char* str);
void Player_NotifyStatus(void);
void Player_SendTrackList(void);
void Player_SendHeartbeat(void);

#endif /* _PLAYER_H_ */
